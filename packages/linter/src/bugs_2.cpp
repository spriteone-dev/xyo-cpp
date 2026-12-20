#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {

namespace {

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool equalsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    return lowerAscii(a) == lowerAscii(b);
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool isMenuLikeBlock(const Block& b) {
    if (b.shadow) return true;
    const std::string& op = b.opcode;
    if (op.find("_menu") != std::string::npos) return true;
    if (endsWith(op, "menu")) return true;
    if (op == "sensing_keyoptions" || op == "looks_costume" || op == "looks_backdrops" ||
        op == "note" || op == "colour_picker" || op == "math_number" || op == "text") {
        return true;
    }
    return false;
}

bool isProcedureRoot(const Block& b) {
    return b.opcode == "procedures_definition";
}

bool isScriptHatOpcode(const std::string& opcode) {
    return isEventHat(opcode) || opcode == "control_start_as_clone";
}

bool isLooseRoot(const Block& b) {
    return !isProcedureRoot(b) && !isScriptHatOpcode(b.opcode);
}

std::vector<const Block*> collectScriptRoots(const Target& target) {
    std::vector<const Block*> roots;
    for (const auto& id : target.scripts) {
        const Block* b = target.getBlock(id);
        if (!b) continue;
        if (isMenuLikeBlock(*b)) continue;
        roots.push_back(b);
    }
    return roots;
}

std::string scriptBodyStart(const Block& root) {
    if (isLooseRoot(root)) return root.id;
    return root.next;
}

std::string scriptTraversalStart(const Block& root) {
    if (isProcedureRoot(root)) return root.next;
    return root.id;
}

std::vector<const Block*> statementChain(const Target& target, const std::string& startId) {
    std::vector<const Block*> chain;
    std::unordered_set<std::string> seen;
    std::string id = startId;
    while (!id.empty()) {
        if (!seen.insert(id).second) break;
        const Block* b = target.getBlock(id);
        if (!b) break;
        chain.push_back(b);
        id = b->next;
    }
    return chain;
}

std::string substackStart(const Block& b, const std::string& name) {
    auto it = b.inputs.find(name);
    if (it == b.inputs.end()) return "";
    return it->second.blockId;
}

void walkReachableBlocks(const Target& target, const std::string& startId,
                         const std::function<void(const Block&)>& fn) {
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;
        fn(*b);
        for (const auto& [key, in] : b->inputs) {
            (void)key;
            if (!in.blockId.empty()) rec(in.blockId);
        }
        if (!b->next.empty()) rec(b->next);
    };
    rec(startId);
}

void visitStatementLists(const Target& target, const std::string& startId,
                         const std::function<void(const std::vector<const Block*>&)>& fn) {
    if (startId.empty()) return;
    std::unordered_set<std::string> visitedLists;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visitedLists.insert(id).second) return;
        std::vector<const Block*> stmts = statementChain(target, id);
        if (stmts.empty()) return;
        fn(stmts);
        for (const Block* b : stmts) {
            std::string s1 = substackStart(*b, "SUBSTACK");
            if (!s1.empty()) rec(s1);
            std::string s2 = substackStart(*b, "SUBSTACK2");
            if (!s2.empty()) rec(s2);
        }
    };
    rec(startId);
}

template <typename Fn>
void forEachScriptEntity(const Target& target, bool ignoreLooseBlocks, Fn&& fn) {
    for (const Block* root : collectScriptRoots(target)) {
        bool proc = isProcedureRoot(*root);
        bool loose = isLooseRoot(*root);
        if (loose && ignoreLooseBlocks) continue;
        fn(*root, proc, loose);
    }
}

bool literalMessageName(const Input& in, std::string& out) {
    if (!in.isLiteral) return false;
    if (in.literalType == 10 || in.literalType == 11) {
        out = in.literalValue;
        return true;
    }
    return false;
}

bool literalStringValue(const Input& in, std::string& out) {
    if (!in.isLiteral) return false;
    if (in.literalType == 9 || in.literalType == 10 || in.literalType == 11) {
        out = in.literalValue;
        return true;
    }
    return false;
}

std::string variableKeyFromField(const Block& b, const std::string& fieldName) {
    auto it = b.fields.find(fieldName);
    if (it == b.fields.end()) return "";
    const std::string& v = !it->second.id.empty() ? it->second.id : it->second.value;
    return "v:" + v;
}

std::string listKeyFromField(const Block& b) {
    auto it = b.fields.find("LIST");
    if (it == b.fields.end()) return "";
    const std::string& v = !it->second.id.empty() ? it->second.id : it->second.value;
    return "l:" + v;
}

std::string variableKeyFromLiteral(const Input& in) {
    const std::string& v = !in.literalId.empty() ? in.literalId : in.literalValue;
    return "v:" + v;
}

Issue makeBugIssue(const char* finderName, IssueSeverity severity, const Target& target,
                   const std::string& scriptId, const std::string& blockId,
                   const std::string& hint) {
    Issue iss;
    iss.finderName = finderName;
    iss.type = IssueType::Bug;
    iss.severity = severity;
    iss.actorName = target.name;
    iss.scriptId = scriptId;
    iss.blockId = blockId;
    iss.hint = hint;
    return iss;
}

// ---------------------------------------------------------------------------
// HideWithoutShow
// ---------------------------------------------------------------------------

bool isHideVisibleChangeOpcode(const std::string& op) {
    static const std::unordered_set<std::string> kOpcodes = {
        // SpriteMotionStmt
        "motion_movesteps", "motion_turnright", "motion_turnleft", "motion_gotoxy",
        "motion_goto", "motion_glideto", "motion_glidesecstoxy", "motion_pointindirection",
        "motion_pointtowards", "motion_changexby", "motion_changeyby", "motion_setx",
        "motion_sety", "motion_ifonedgebounce", "motion_setrotationstyle", "sensing_setdragmode",
        // SpriteLookStmt (Show and Hide are visited separately and do not count here)
        "looks_sayforsecs", "looks_say", "looks_thinkforsecs", "looks_think",
        "looks_switchcostumeto", "looks_nextcostume", "looks_changesizeby", "looks_setsizeto",
        "looks_gotofrontback", "looks_goforwardbackwardlayers",
        // ActorLookStmt
        "sensing_askandwait", "looks_nextbackdrop", "looks_switchbackdroptoandwait",
        "looks_switchbackdropto", "looks_cleargraphiceffects", "data_showvariable",
        "data_hidevariable", "data_showlist", "data_hidelist", "looks_changeeffectby",
        "looks_seteffectto",
    };
    return kOpcodes.count(op) > 0;
}

class HideWithoutShowFinder final : public IssueFinder {
public:
    std::string name() const override { return "hide_without_show"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool) const override {
        for (const Target& target : program.targets) {
            bool hasHide = false;
            bool hasShow = false;
            bool hasVisibleChange = false;
            const Block* firstHide = nullptr;
            std::string firstHideScript;

            for (const Block* root : collectScriptRoots(target)) {
                // LitterBox always ignores scripts with a Never event (loose blocks)
                // here, even when ignoreLooseBlocks is false.
                if (isLooseRoot(*root)) continue;
                std::string scriptId = root->id;
                std::string start = scriptBodyStart(*root);
                if (start.empty()) continue;

                walkReachableBlocks(target, start, [&](const Block& b) {
                    if (b.opcode == "looks_show") {
                        hasShow = true;
                    } else if (b.opcode == "looks_hide") {
                        if (!hasHide) {
                            firstHide = &b;
                            firstHideScript = scriptId;
                        }
                        hasHide = true;
                    } else if (isHideVisibleChangeOpcode(b.opcode)) {
                        hasVisibleChange = true;
                    }
                });
            }

            if (hasHide && !hasShow && hasVisibleChange && firstHide) {
                out.push_back(makeBugIssue(
                    "hide_without_show", IssueSeverity::High, target, firstHideScript,
                    firstHide->id,
                    "The program uses a hide block, but no show block."));
            }
        }
    }
};

// ---------------------------------------------------------------------------
// IllegalParameterRefactor
// ---------------------------------------------------------------------------

bool isBooleanInputSlot(const std::string& opcode, const std::string& inputName) {
    if (opcode == "control_if" || opcode == "control_if_else" ||
        opcode == "control_repeat_until" || opcode == "control_while" ||
        opcode == "control_wait_until") {
        return inputName == "CONDITION";
    }
    if (opcode == "operator_and" || opcode == "operator_or") {
        return inputName == "OPERAND1" || inputName == "OPERAND2";
    }
    if (opcode == "operator_not") return inputName == "OPERAND";
    return false;
}

class IllegalParameterRefactorFinder final : public IssueFinder {
public:
    std::string name() const override { return "illegal_parameter_refactor"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool) const override {
        for (const Target& target : program.targets) {
            for (const ProcedureInfo& pi : target.procedures) {
                const Block* def = target.getBlock(pi.defBlockId);
                if (!def || def->next.empty()) continue;

                const Block* proto = target.getBlock(pi.protoBlockId);
                if (!proto) {
                    const Input* cb = getInput(*def, "custom_block");
                    if (cb && !cb->blockId.empty()) proto = target.getBlock(cb->blockId);
                }

                std::vector<std::string> argIds = pi.argIds;
                std::vector<std::string> argNames = pi.argNames;
                std::vector<std::string> argDefaults = pi.argDefaults;
                if (proto && proto->hasMutation) {
                    if (argIds.empty()) argIds = proto->mutation.argumentIds;
                    if (argNames.empty()) argNames = proto->mutation.argumentNames;
                    if (argDefaults.empty()) argDefaults = proto->mutation.argumentDefaults;
                }

                std::unordered_map<std::string, bool> paramIsBoolean;
                for (size_t i = 0; i < argNames.size(); ++i) {
                    bool isBool = false;
                    bool known = false;
                    if (proto && i < argIds.size()) {
                        auto it = proto->inputs.find(argIds[i]);
                        if (it != proto->inputs.end() && !it->second.blockId.empty()) {
                            const Block* rep = target.getBlock(it->second.blockId);
                            if (rep) {
                                if (rep->opcode == "argument_reporter_boolean") {
                                    isBool = true;
                                    known = true;
                                } else if (rep->opcode == "argument_reporter_string_number") {
                                    isBool = false;
                                    known = true;
                                }
                            }
                        }
                    }
                    if (!known && i < argDefaults.size()) {
                        isBool = (argDefaults[i] == "true" || argDefaults[i] == "false");
                    }
                    paramIsBoolean[argNames[i]] = isBool;
                }

                walkReachableBlocks(target, def->next, [&](const Block& b) {
                    for (const auto& [inputName, in] : b.inputs) {
                        if (!isBooleanInputSlot(b.opcode, inputName)) continue;
                        if (in.blockId.empty()) continue;
                        const Block* rep = target.getBlock(in.blockId);
                        if (!rep) continue;
                        if (rep->opcode != "argument_reporter_boolean" &&
                            rep->opcode != "argument_reporter_string_number") {
                            continue;
                        }
                        std::string paramName = getFieldValue(*rep, "VALUE");
                        auto it = paramIsBoolean.find(paramName);
                        if (it == paramIsBoolean.end() || it->second) continue;
                        out.push_back(makeBugIssue(
                            "illegal_parameter_refactor", IssueSeverity::Medium, target,
                            pi.defBlockId, rep->id,
                            "Parameter '" + paramName +
                                "' is used as a boolean, but its type is not boolean."));
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// ImmediateDeleteCloneAfterBroadcast
// ---------------------------------------------------------------------------

class ImmediateDeleteCloneAfterBroadcastFinder final : public IssueFinder {
public:
    std::string name() const override { return "immediate_delete_clone_after_broadcast"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachScriptEntity(target, ignoreLooseBlocks, [&](const Block& root, bool, bool) {
                std::string start = scriptBodyStart(root);
                if (start.empty()) return;
                visitStatementLists(target, start, [&](const std::vector<const Block*>& stmts) {
                    if (stmts.size() < 2) return;
                    const Block& last = *stmts.back();
                    const Block& prev = *stmts[stmts.size() - 2];
                    if (last.opcode != "control_delete_this_clone") return;
                    if (prev.opcode != "event_broadcast") return;

                    std::string msg;
                    const Input* in = getInput(prev, "BROADCAST_INPUT");
                    if (in) literalMessageName(*in, msg);
                    std::string hint =
                        "The script deletes the clone immediately after broadcasting";
                    if (!msg.empty()) hint += " '" + msg + "'";
                    hint += ". Use broadcast and wait instead.";
                    out.push_back(makeBugIssue(
                        "immediate_delete_clone_after_broadcast", IssueSeverity::Low, target,
                        root.id, prev.id, hint));
                });
            });
        }
    }
};

// ---------------------------------------------------------------------------
// ImmediateStopAfterSayThink
// ---------------------------------------------------------------------------

class ImmediateStopAfterSayThinkFinder final : public IssueFinder {
public:
    std::string name() const override { return "immediate_stop_after_say_think"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        int actorsWithCode = 0;
        for (const Target& t : program.targets) {
            if (!collectScriptRoots(t).empty()) actorsWithCode++;
        }
        bool hasMultipleActorsWithCode = actorsWithCode > 1;

        for (const Target& target : program.targets) {
            forEachScriptEntity(target, ignoreLooseBlocks, [&](const Block& root, bool, bool) {
                std::string start = scriptBodyStart(root);
                if (start.empty()) return;
                visitStatementLists(target, start, [&](const std::vector<const Block*>& stmts) {
                    if (stmts.size() < 2) return;
                    const Block& last = *stmts.back();
                    const Block& prev = *stmts[stmts.size() - 2];
                    if (last.opcode != "control_stop") return;
                    if (getFieldValue(last, "STOP_OPTION") != "all") return;
                    std::string kind;
                    if (prev.opcode == "looks_say" || prev.opcode == "looks_think") {
                        kind = prev.opcode == "looks_say" ? "say" : "think";
                    } else {
                        return;
                    }
                    std::string hint = "The script stops everything immediately after the " +
                                       kind + " block. The text is never shown.";
                    if (hasMultipleActorsWithCode) {
                        hint += " Other actors also contain code; notify them before stopping.";
                    }
                    out.push_back(makeBugIssue(
                        "immediate_stop_after_say_think", IssueSeverity::Low, target, root.id,
                        prev.id, hint));
                });
            });
        }
    }
};

// ---------------------------------------------------------------------------
// InappropriateHandlerDeleteClone
// ---------------------------------------------------------------------------

class InappropriateHandlerDeleteCloneFinder final : public IssueFinder {
public:
    std::string name() const override { return "inappropriate_handler_delete_clone"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : collectScriptRoots(target)) {
                if (isProcedureRoot(*root) || isLooseRoot(*root)) continue;
                if (root->opcode != "event_whenflagclicked") continue;
                std::string start = root->next;
                if (start.empty()) continue;
                visitStatementLists(target, start, [&](const std::vector<const Block*>& stmts) {
                    for (const Block* b : stmts) {
                        if (b->opcode != "control_delete_this_clone") continue;
                        out.push_back(makeBugIssue(
                            "inappropriate_handler_delete_clone", IssueSeverity::Low, target,
                            root->id, b->id,
                            "The script contains delete this clone in a when green flag clicked "
                            "handler, where it is unclear which clone is affected."));
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// InterruptedLoopSensing
// ---------------------------------------------------------------------------

struct InterruptedLoopSensingState {
    struct Ctx {
        std::string rootId;
        bool topLevel = false;
    };

    const Target* target = nullptr;
    std::vector<Issue>* out = nullptr;
    std::string scriptId;

    bool inCondition = false;
    bool insideEquals = false;
    bool sensingCollision = false;
    bool sensingOther = false;
    bool insideForever = false;
    bool insideControl = false;
    bool hasStop = false;
    bool hasStopInIf = false;
    bool checkingStop = false;
    bool checkingVariable = false;
    bool visitOuter = false;
    std::string blockName;
    std::string variableName;

    static bool isBlockingOpcode(const std::string& op) {
        return op == "motion_glideto" || op == "motion_glidesecstoxy" ||
               op == "control_wait" || op == "looks_thinkforsecs" ||
               op == "sound_playuntildone" || op == "looks_sayforsecs" ||
               op == "control_wait_until";
    }

    static std::string blockingLabel(const std::string& op) {
        if (op == "motion_glideto") return "glide to";
        if (op == "motion_glidesecstoxy") return "glide to x y";
        if (op == "control_wait") return "wait";
        if (op == "looks_thinkforsecs") return "think for seconds";
        if (op == "sound_playuntildone") return "play sound until done";
        if (op == "looks_sayforsecs") return "say for seconds";
        if (op == "control_wait_until") return "wait until";
        return op;
    }

    void emitBlockingIssue(const Block& b) {
        std::string hint = "The " + blockingLabel(b.opcode) +
                           " block interrupts the checking of the condition in the " +
                           blockName + " block.";
        out->push_back(makeBugIssue("interrupted_loop_sensing", IssueSeverity::Low, *target,
                                    scriptId, b.id, hint));
    }

    void visitChain(const std::string& startId, const Ctx& ctx) {
        if (startId.empty()) return;
        std::unordered_set<std::string> seen;
        std::string id = startId;
        while (!id.empty()) {
            if (!seen.insert(id).second) break;
            const Block* b = target->getBlock(id);
            if (!b) break;
            visitStmt(*b, ctx);
            id = b->next;
        }
    }

    void visitExprInput(const Input& in, const Ctx& ctx) {
        if (in.isLiteral) {
            if (in.literalType == 12) {
                if (!checkingVariable && !checkingStop && insideEquals && !visitOuter) {
                    sensingOther = true;
                    variableName = variableKeyFromLiteral(in);
                }
            }
            return;
        }
        if (in.blockId.empty()) return;
        const Block* b = target->getBlock(in.blockId);
        if (!b) return;
        visitExprBlock(*b, ctx);
    }

    void visitExprBlock(const Block& b, const Ctx& ctx) {
        const std::string& op = b.opcode;
        if (op == "operator_equals") {
            if (!checkingVariable && !checkingStop) {
                if (inCondition) insideEquals = true;
                for (const auto& [key, in] : b.inputs) {
                    (void)key;
                    visitExprInput(in, ctx);
                }
                insideEquals = false;
            }
            return;
        }
        if (op == "sensing_touchingobject" || op == "sensing_touchingcolor" ||
            op == "sensing_coloristouchingcolor") {
            if (!checkingVariable && !checkingStop && !visitOuter &&
                (inCondition || insideControl || insideForever)) {
                sensingCollision = true;
                visitOuterBlocks(ctx);
            }
            return;
        }
        if (op == "sensing_distanceto") {
            if (!checkingVariable && !checkingStop && !visitOuter &&
                (inCondition || insideControl || insideForever)) {
                sensingCollision = true;
            }
            return;
        }
        if (op == "sensing_keypressed" || op == "sensing_mousedown") {
            if (!checkingVariable && !checkingStop && !visitOuter &&
                (inCondition || insideControl || insideForever)) {
                sensingOther = true;
                visitOuterBlocks(ctx);
            }
            return;
        }
        if (op == "data_variable") {
            if (!checkingVariable && !checkingStop && insideEquals && !visitOuter) {
                sensingOther = true;
                variableName = variableKeyFromField(b, "VARIABLE");
            }
            return;
        }
        if (op == "data_itemoflist") {
            if (!checkingVariable && !checkingStop && insideEquals && !visitOuter) {
                sensingOther = true;
                variableName = listKeyFromField(b);
            }
            return;
        }
        for (const auto& [key, in] : b.inputs) {
            (void)key;
            visitExprInput(in, ctx);
        }
    }

    void visitOuterBlocks(const Ctx& ctx) {
        visitOuter = true;
        if (!ctx.topLevel && !ctx.rootId.empty()) {
            visitChain(ctx.rootId, ctx);
        }
        visitOuter = false;
    }

    void checkForVariableChange(const std::string& startId) {
        checkingVariable = true;
        if (!startId.empty()) {
            std::unordered_set<std::string> seen;
            std::string id = startId;
            while (!id.empty()) {
                if (!seen.insert(id).second) break;
                const Block* b = target->getBlock(id);
                if (!b) break;
                const std::string& op = b->opcode;
                if (op == "data_setvariableto" || op == "data_changevariableby") {
                    if (variableKeyFromField(*b, "VARIABLE") == variableName) {
                        sensingOther = false;
                    }
                } else if (op == "data_addtolist" || op == "data_deleteoflist" ||
                           op == "data_deletealloflist" || op == "data_insertatlist" ||
                           op == "data_replaceitemoflist") {
                    if (listKeyFromField(*b) == variableName) {
                        sensingOther = false;
                    }
                }
                id = b->next;
            }
        }
        checkingVariable = false;
        variableName.clear();
    }

    void checkForStop(const std::string& startId) {
        checkingStop = true;
        if (!startId.empty()) {
            Ctx ctx{startId, false};
            visitChain(startId, ctx);
        }
        checkingStop = false;
        if (hasStop) {
            sensingCollision = false;
            sensingOther = false;
        }
        hasStop = false;
    }

    void visitStmt(const Block& b, const Ctx& ctx) {
        const std::string& op = b.opcode;

        if (op == "control_forever") {
            if (!checkingVariable && !visitOuter) {
                insideForever = true;
                std::string sub = substackStart(b, "SUBSTACK");
                if (!sub.empty()) visitChain(sub, Ctx{sub, false});
                insideForever = false;
            }
            return;
        }

        if (op == "control_repeat_until") {
            if (!checkingVariable && !checkingStop && !visitOuter) {
                blockName = "until";
                inCondition = true;
                const Input* cond = getInput(b, "CONDITION");
                if (cond) visitExprInput(*cond, ctx);
                std::string body = substackStart(b, "SUBSTACK");
                if (!variableName.empty()) checkForVariableChange(body);
                inCondition = false;
                checkForStop(body);
                insideControl = true;
                if (!body.empty()) visitChain(body, Ctx{body, false});
                insideControl = false;
                sensingCollision = false;
                sensingOther = false;
            }
            return;
        }

        if (op == "control_if") {
            std::string body = substackStart(b, "SUBSTACK");
            if (!checkingVariable && !checkingStop && (insideForever || insideControl) &&
                !visitOuter) {
                blockName = "if < > then";
                inCondition = true;
                const Input* cond = getInput(b, "CONDITION");
                if (cond) visitExprInput(*cond, ctx);
                if (!variableName.empty()) checkForVariableChange(body);
                inCondition = false;
                checkForStop(body);
                bool wasInsideControl = insideControl;
                insideControl = true;
                if (!body.empty()) visitChain(body, Ctx{body, false});
                insideControl = wasInsideControl;
                sensingCollision = false;
                sensingOther = false;
            } else if (!checkingVariable && !checkingStop && !visitOuter) {
                const Input* cond = getInput(b, "CONDITION");
                if (cond) visitExprInput(*cond, ctx);
                if (!body.empty()) visitChain(body, Ctx{body, false});
            }
            return;
        }

        if (op == "control_if_else") {
            std::string thenBody = substackStart(b, "SUBSTACK");
            std::string elseBody = substackStart(b, "SUBSTACK2");
            if (!checkingVariable && !checkingStop && !visitOuter) {
                if (insideForever || insideControl) {
                    blockName = "if < > then else";
                    inCondition = true;
                    const Input* cond = getInput(b, "CONDITION");
                    if (cond) visitExprInput(*cond, ctx);
                    if (!variableName.empty()) {
                        checkForVariableChange(thenBody);
                        checkForVariableChange(elseBody);
                    }
                    inCondition = false;
                    checkForStop(thenBody);
                    checkForStop(elseBody);
                    bool wasInsideControl = insideControl;
                    insideControl = true;
                    if (!thenBody.empty()) visitChain(thenBody, Ctx{thenBody, false});
                    if (!elseBody.empty()) visitChain(elseBody, Ctx{elseBody, false});
                    insideControl = wasInsideControl;
                    sensingCollision = false;
                    sensingOther = false;
                } else {
                    const Input* cond = getInput(b, "CONDITION");
                    if (cond) visitExprInput(*cond, ctx);
                    if (!thenBody.empty()) visitChain(thenBody, Ctx{thenBody, false});
                    if (!elseBody.empty()) visitChain(elseBody, Ctx{elseBody, false});
                }
            } else if (!hasStop && checkingStop && !visitOuter) {
                if (!thenBody.empty()) visitChain(thenBody, Ctx{thenBody, false});
                if (hasStop) {
                    hasStop = false;
                    hasStopInIf = true;
                }
                if (hasStopInIf) {
                    if (!elseBody.empty()) visitChain(elseBody, Ctx{elseBody, false});
                    hasStopInIf = false;
                }
            }
            return;
        }

        if (op == "control_repeat") {
            for (const auto& [key, in] : b.inputs) {
                if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
                visitExprInput(in, ctx);
            }
            std::string body = substackStart(b, "SUBSTACK");
            if (!body.empty()) visitChain(body, Ctx{body, false});
            return;
        }

        if (op == "control_stop") {
            if (checkingStop) {
                std::string opt = getFieldValue(b, "STOP_OPTION");
                if (opt == "all" || opt == "this script") hasStop = true;
            }
            return;
        }

        if (isBlockingOpcode(op)) {
            if (!checkingVariable && !checkingStop && insideControl &&
                (sensingCollision || sensingOther)) {
                emitBlockingIssue(b);
            }
            if (visitOuter && !blockName.empty()) {
                emitBlockingIssue(b);
            }
            return;
        }

        if (op == "data_setvariableto") {
            if (checkingVariable) {
                if (variableKeyFromField(b, "VARIABLE") == variableName) {
                    sensingOther = false;
                }
                return;
            }
            if (!checkingStop && !visitOuter) {
                for (const auto& [key, in] : b.inputs) {
                    (void)key;
                    visitExprInput(in, ctx);
                }
            }
            return;
        }

        if (op == "data_changevariableby") {
            if (checkingVariable && variableKeyFromField(b, "VARIABLE") == variableName) {
                sensingOther = false;
            }
            return;
        }

        if (op == "data_addtolist" || op == "data_deleteoflist" ||
            op == "data_deletealloflist" || op == "data_insertatlist" ||
            op == "data_replaceitemoflist") {
            if (checkingVariable && listKeyFromField(b) == variableName) {
                sensingOther = false;
            }
            return;
        }

        // Default visitChildren: expression inputs and any substacks.
        for (const auto& [key, in] : b.inputs) {
            if (key == "SUBSTACK" || key == "SUBSTACK2") {
                if (!in.blockId.empty()) {
                    visitChain(in.blockId, Ctx{in.blockId, false});
                }
            } else {
                visitExprInput(in, ctx);
            }
        }
    }
};

class InterruptedLoopSensingFinder final : public IssueFinder {
public:
    std::string name() const override { return "interrupted_loop_sensing"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        InterruptedLoopSensingState st;
        st.out = &out;
        for (const Target& target : program.targets) {
            st.target = &target;
            for (const Block* root : collectScriptRoots(target)) {
                if (isProcedureRoot(*root)) {
                    if (root->next.empty()) continue;
                    st.scriptId = root->id;
                    st.visitChain(root->next,
                                  InterruptedLoopSensingState::Ctx{root->next, true});
                } else {
                    bool loose = isLooseRoot(*root);
                    if (loose && ignoreLooseBlocks) continue;
                    st.scriptId = root->id;
                    std::string start = scriptBodyStart(*root);
                    if (start.empty()) continue;
                    st.visitChain(start, InterruptedLoopSensingState::Ctx{start, true});
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// InvalidActorBlocks
// ---------------------------------------------------------------------------

bool isSpriteOnlyOpcodeForStage(const std::string& op) {
    static const std::unordered_set<std::string> kOpcodes = {
        // Sprite motion statements
        "motion_movesteps", "motion_turnright", "motion_turnleft", "motion_gotoxy",
        "motion_goto", "motion_glideto", "motion_glidesecstoxy", "motion_pointindirection",
        "motion_pointtowards", "motion_changexby", "motion_changeyby", "motion_setx",
        "motion_sety", "motion_ifonedgebounce", "motion_setrotationstyle", "sensing_setdragmode",
        // Sprite look statements
        "looks_show", "looks_hide", "looks_sayforsecs", "looks_say",
        "looks_thinkforsecs", "looks_think", "looks_switchcostumeto", "looks_nextcostume",
        "looks_changesizeby", "looks_setsizeto", "looks_gotofrontback",
        "looks_goforwardbackwardlayers",
        // Sprite-only events and termination
        "event_whenthisspriteclicked", "control_start_as_clone", "control_delete_this_clone",
        // Sprite motion reporters
        "motion_xposition", "motion_yposition", "motion_direction",
        // Sprite look reporters
        "looks_costumenumbername", "looks_size",
        // Touchable/distance reporters
        "sensing_touchingobject", "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_distanceto",
        // Pen statements (pen_clear is not reported by LitterBox)
        "pen_penDown", "pen_penUp", "pen_stamp", "pen_setPenColorParamTo",
        "pen_setPenColorToColor", "pen_setPenSizeTo", "pen_changePenColorParamBy",
        "pen_changePenSizeBy",
    };
    return kOpcodes.count(op) > 0;
}

bool isCreateCloneMyself(const Target& target, const Block& b) {
    if (b.opcode != "control_create_clone_of") return false;
    const Input* in = getInput(b, "CLONE_OPTION");
    if (!in) return false;
    if (in->shadowType == 1 && !in->blockId.empty()) {
        const Block* menu = target.getBlock(in->blockId);
        if (!menu) return false;
        return getFieldValue(*menu, "CLONE_OPTION") == "_myself_";
    }
    return false;
}

class InvalidActorBlocksFinder final : public IssueFinder {
public:
    std::string name() const override { return "invalid_actor_blocks"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachScriptEntity(target, ignoreLooseBlocks, [&](const Block& root, bool, bool) {
                std::string start = scriptTraversalStart(root);
                if (start.empty()) return;
                walkReachableBlocks(target, start, [&](const Block& b) {
                    if (target.isStage) {
                        bool bad = isSpriteOnlyOpcodeForStage(b.opcode) ||
                                   isCreateCloneMyself(target, b);
                        if (bad) {
                            out.push_back(makeBugIssue(
                                "invalid_actor_blocks", IssueSeverity::High, target, root.id,
                                b.id,
                                "This block is designed for sprites only and will not work on "
                                "the stage."));
                        }
                    } else {
                        if (b.opcode == "looks_switchbackdroptoandwait" ||
                            b.opcode == "event_whenstageclicked") {
                            out.push_back(makeBugIssue(
                                "invalid_actor_blocks", IssueSeverity::High, target, root.id,
                                b.id,
                                "This block is designed for the stage only and will not work on "
                                "a sprite."));
                        }
                    }
                });
            });
        }
    }
};

// ---------------------------------------------------------------------------
// InvalidNumberString
// ---------------------------------------------------------------------------

std::string trimAscii(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && static_cast<unsigned char>(s[b]) <= 0x20) b++;
    while (e > b && static_cast<unsigned char>(s[e - 1]) <= 0x20) e--;
    return s.substr(b, e - b);
}

bool isDigitChar(char c) { return c >= '0' && c <= '9'; }

bool isAllowedNumberChars(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (!(isDigitChar(c) || c == 'e' || c == 'E' || c == '.' || c == '+' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool isValidNumberString(const std::string& s) {
    size_t i = 0;
    size_t n = s.size();
    if (i < n && (s[i] == '+' || s[i] == '-')) i++;
    size_t intDigits = 0;
    size_t fracDigits = 0;
    while (i < n && isDigitChar(s[i])) {
        i++;
        intDigits++;
    }
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && isDigitChar(s[i])) {
            i++;
            fracDigits++;
        }
    }
    if (intDigits == 0 && fracDigits == 0) return false;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        size_t expDigits = 0;
        while (i < n && isDigitChar(s[i])) {
            i++;
            expDigits++;
        }
        if (expDigits == 0) return false;
    }
    return i == n;
}

bool isInvalidNumberStringValue(const std::string& text) {
    std::string trimmed = trimAscii(text);
    return isAllowedNumberChars(trimmed) && !isValidNumberString(trimmed);
}

bool isStringOnlyInput(const std::string& opcode, const std::string& inputName) {
    if (opcode == "looks_say" || opcode == "looks_sayforsecs" ||
        opcode == "looks_think" || opcode == "looks_thinkforsecs") {
        return inputName == "MESSAGE";
    }
    if (opcode == "event_broadcast" || opcode == "event_broadcastandwait") {
        return inputName == "BROADCAST_INPUT";
    }
    if (opcode == "operator_join") return inputName == "STRING1" || inputName == "STRING2";
    if (opcode == "operator_letter_of") return inputName == "STRING";
    if (opcode == "operator_length") return inputName == "STRING";
    if (opcode == "operator_contains") return inputName == "STRING1" || inputName == "STRING2";
    if (opcode == "data_listcontainsitem" || opcode == "data_addtolist" ||
        opcode == "data_replaceitemoflist" || opcode == "data_insertatlist") {
        return inputName == "ITEM";
    }
    if (opcode == "sensing_askandwait") return inputName == "QUESTION";
    if (opcode == "translate_getTranslate") return inputName == "WORDS";
    if (opcode == "text2speech_speakAndWait") return inputName == "WORDS";
    if (opcode == "pen_setPenColorParamTo" || opcode == "pen_changePenColorParamBy") {
        return inputName == "COLOR_PARAM";
    }
    if (opcode == "motion_goto" || opcode == "motion_glideto") return inputName == "TO";
    if (opcode == "motion_pointtowards") return inputName == "TOWARDS";
    if (opcode == "sensing_distanceto") return inputName == "DISTANCETOMENU";
    return false;
}

class InvalidNumberStringFinder final : public IssueFinder {
public:
    std::string name() const override { return "invalid_number_string"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachScriptEntity(target, ignoreLooseBlocks, [&](const Block& root, bool, bool) {
                std::string start = scriptTraversalStart(root);
                if (start.empty()) return;
                walkReachableBlocks(target, start, [&](const Block& b) {
                    for (const auto& [inputName, in] : b.inputs) {
                        if (!in.isLiteral || in.literalType != 10) continue;
                        if (isStringOnlyInput(b.opcode, inputName)) continue;
                        if (!isInvalidNumberStringValue(in.literalValue)) continue;
                        out.push_back(makeBugIssue(
                            "invalid_number_string", IssueSeverity::Low, target, root.id, b.id,
                            "The string '" + in.literalValue +
                                "' looks like a number, but is not a valid number."));
                    }
                });
            });
        }
    }
};

// ---------------------------------------------------------------------------
// KeySetPosition
// ---------------------------------------------------------------------------

int keyCodeFromMenuValue(const std::string& keyValue) {
    if (keyValue == "space") return 32;
    if (keyValue == "up arrow") return 38;
    if (keyValue == "down arrow") return 40;
    if (keyValue == "left arrow") return 37;
    if (keyValue == "right arrow") return 39;
    if (keyValue == "any") return 0;
    if (!keyValue.empty()) return static_cast<unsigned char>(keyValue[0]);
    return 0;
}

int keyCodeFromStringLiteral(const std::string& value) {
    std::string lower = lowerAscii(value);
    if (lower == "up arrow") return 38;
    if (lower == "down arrow") return 40;
    if (lower == "left arrow") return 37;
    if (lower == "right arrow") return 39;
    if (lower.size() == 1) return static_cast<unsigned char>(lower[0]);
    return -1;
}

bool isVerticalKey(int key) {
    return key == 38 || key == 40 || key == 'w' || key == 'W' || key == 's' || key == 'S';
}

bool isHorizontalKey(int key) {
    return key == 37 || key == 39 || key == 'a' || key == 'A' || key == 'd' || key == 'D';
}

bool isSupportedKey(int key) { return isVerticalKey(key) || isHorizontalKey(key); }

std::string verticalKeyLabel(int key) {
    if (key == 38) return "up arrow";
    if (key == 40) return "down arrow";
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(key)));
    return std::string(1, c);
}

std::string horizontalKeyLabel(int key) {
    if (key == 37) return "left arrow";
    if (key == 39) return "right arrow";
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(key)));
    return std::string(1, c);
}

int resolveSensingKey(const Target& target, const Block& block) {
    const Input* in = getInput(block, "KEY_OPTION");
    if (!in) return -1;
    if (in->shadowType == 1 && !in->blockId.empty()) {
        const Block* menu = target.getBlock(in->blockId);
        if (!menu) return -1;
        return keyCodeFromMenuValue(getFieldValue(*menu, "KEY_OPTION"));
    }
    if (in->isLiteral) {
        if (in->literalType == 10 || in->literalType == 11) {
            return keyCodeFromStringLiteral(in->literalValue);
        }
        if (in->literalType >= 4 && in->literalType <= 8) {
            char* end = nullptr;
            double v = std::strtod(in->literalValue.c_str(), &end);
            if (end && end != in->literalValue.c_str()) return static_cast<int>(v);
        }
    }
    return -1;
}

void scanConditionKeys(const Target& target, const Input& in, int& lastKey) {
    if (in.isLiteral || in.blockId.empty()) return;
    const Block* b = target.getBlock(in.blockId);
    if (!b) return;
    std::function<void(const Block&)> scanBlock = [&](const Block& blk) {
        if (blk.opcode == "sensing_keypressed") {
            int key = resolveSensingKey(target, blk);
            if (key != -1) lastKey = key;
            return;
        }
        for (const auto& [name, childIn] : blk.inputs) {
            if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
            scanConditionKeys(target, childIn, lastKey);
        }
    };
    scanBlock(*b);
}

bool reportKeySetPosition(const Target& target, const Block& stmt, int key,
                          const std::string& scriptId,
                          std::vector<Issue>& out) {
    std::string axis;
    std::string keyLabel;
    if (isVerticalKey(key) && stmt.opcode == "motion_sety") {
        axis = "y";
        keyLabel = verticalKeyLabel(key);
    } else if (isHorizontalKey(key) && stmt.opcode == "motion_setx") {
        axis = "x";
        keyLabel = horizontalKeyLabel(key);
    } else {
        return false;
    }
    out.push_back(makeBugIssue(
        "key_set_position", IssueSeverity::High, target, scriptId, stmt.id,
        "The script sets the " + axis + " position to a fixed value every time the " +
            keyLabel + " key is pressed. Use change " + axis + " by instead."));
    return true;
}

void checkFirstTwoKeyStatements(const Target& target, const std::string& startId, int key,
                                const std::string& scriptId, std::vector<Issue>& out) {
    std::vector<const Block*> stmts = statementChain(target, startId);
    size_t limit = std::min<size_t>(stmts.size(), 2);
    for (size_t i = 0; i < limit; ++i) {
        if (reportKeySetPosition(target, *stmts[i], key, scriptId, out)) break;
    }
}

void scanKeySetPositionIfs(const Target& target, const std::string& startId,
                           const std::string& scriptId, std::vector<Issue>& out) {
    if (startId.empty()) return;
    std::vector<const Block*> stmts = statementChain(target, startId);
    for (const Block* b : stmts) {
        if (b->opcode == "control_if") {
            int lastKey = -1;
            const Input* cond = getInput(*b, "CONDITION");
            if (cond) scanConditionKeys(target, *cond, lastKey);
            if (lastKey != -1 && isSupportedKey(lastKey)) {
                checkFirstTwoKeyStatements(target, substackStart(*b, "SUBSTACK"), lastKey,
                                           scriptId, out);
            }
            std::string thenStart = substackStart(*b, "SUBSTACK");
            if (!thenStart.empty()) {
                scanKeySetPositionIfs(target, thenStart, scriptId, out);
            }
        } else {
            std::string s1 = substackStart(*b, "SUBSTACK");
            if (!s1.empty()) scanKeySetPositionIfs(target, s1, scriptId, out);
            std::string s2 = substackStart(*b, "SUBSTACK2");
            if (!s2.empty()) scanKeySetPositionIfs(target, s2, scriptId, out);
        }
    }
}

class KeySetPositionFinder final : public IssueFinder {
public:
    std::string name() const override { return "key_set_position"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : collectScriptRoots(target)) {
                if (isProcedureRoot(*root) || isLooseRoot(*root)) continue;
                if (root->opcode == "event_whenkeypressed") {
                    if (root->next.empty()) continue;
                    int key = keyCodeFromMenuValue(getFieldValue(*root, "KEY_OPTION"));
                    if (!isSupportedKey(key)) continue;
                    checkFirstTwoKeyStatements(target, root->next, key, root->id, out);
                } else if (root->opcode == "event_whenflagclicked" ||
                           root->opcode == "control_start_as_clone") {
                    if (root->next.empty()) continue;
                    scanKeySetPositionIfs(target, root->next, root->id, out);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// MessageAsLiteral
// ---------------------------------------------------------------------------

struct LiteralOccurrence {
    std::string text;
    std::string blockId;
    std::string scriptId;
    std::string actorName;
};

class MessageAsLiteralFinder final : public IssueFinder {
public:
    std::string name() const override { return "message_as_literal"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<std::string> sentMessages;
        std::vector<LiteralOccurrence> potentialLiterals;

        for (const Target& target : program.targets) {
            std::unordered_set<std::string> visited;
            for (const Block* root : collectScriptRoots(target)) {
                if (isLooseRoot(*root) && ignoreLooseBlocks) continue;
                std::string scriptId = root->id;
                std::string start = scriptTraversalStart(*root);
                if (start.empty()) continue;

                std::function<void(const std::string&)> rec = [&](const std::string& id) {
                    if (id.empty() || !visited.insert(id).second) return;
                    const Block* b = target.getBlock(id);
                    if (!b) return;

                    if (b->opcode == "event_broadcast" ||
                        b->opcode == "event_broadcastandwait") {
                        const Input* in = getInput(*b, "BROADCAST_INPUT");
                        std::string msg;
                        if (in && literalMessageName(*in, msg)) sentMessages.insert(msg);
                        // Do not visit children of broadcast blocks.
                    } else if (b->opcode == "event_whenbroadcastreceived") {
                        // Do not visit the message part of a receive event.
                    } else {
                        for (const auto& [inputName, in] : b->inputs) {
                            (void)inputName;
                            if (in.isLiteral && in.literalType == 10) {
                                potentialLiterals.push_back(
                                    LiteralOccurrence{in.literalValue, b->id, scriptId,
                                                      target.name});
                            }
                        }
                        for (const auto& [inputName, in] : b->inputs) {
                            (void)inputName;
                            if (!in.blockId.empty()) rec(in.blockId);
                        }
                    }
                    if (!b->next.empty()) rec(b->next);
                };
                rec(start);
            }
        }

        std::set<std::string> definedMessages;
        for (const Target& target : program.targets) {
            for (const auto& [id, name] : target.broadcasts) {
                (void)id;
                definedMessages.insert(name);
            }
        }
        std::set<std::string> unsentMessages;
        for (const std::string& msg : definedMessages) {
            if (sentMessages.count(msg) == 0) unsentMessages.insert(msg);
        }

        for (const LiteralOccurrence& occ : potentialLiterals) {
            bool matches = false;
            for (const std::string& unsent : unsentMessages) {
                if (equalsIgnoreCase(unsent, occ.text)) {
                    matches = true;
                    break;
                }
            }
            if (!matches) continue;
            Issue iss;
            iss.finderName = "message_as_literal";
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::High;
            iss.actorName = occ.actorName;
            iss.scriptId = occ.scriptId;
            iss.blockId = occ.blockId;
            iss.hint = "You are using the name of a message as text: '" + occ.text +
                       "'. Probably you meant to use a broadcast block.";
            out.push_back(std::move(iss));
        }
    }
};

// ---------------------------------------------------------------------------
// MessageNeverReceived
// ---------------------------------------------------------------------------

struct BroadcastOccurrence {
    std::string message;
    std::string blockId;
    std::string scriptId;
    std::string actorName;
};

class MessageNeverReceivedFinder final : public IssueFinder {
public:
    std::string name() const override { return "message_never_received"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<BroadcastOccurrence> sent;
        std::vector<std::string> received;

        for (const Target& target : program.targets) {
            forEachScriptEntity(target, ignoreLooseBlocks, [&](const Block& root, bool, bool) {
                std::string start = scriptTraversalStart(root);
                if (start.empty()) return;
                walkReachableBlocks(target, start, [&](const Block& b) {
                    if (b.opcode == "event_broadcast" ||
                        b.opcode == "event_broadcastandwait") {
                        const Input* in = getInput(b, "BROADCAST_INPUT");
                        std::string msg;
                        if (in && literalMessageName(*in, msg)) {
                            sent.push_back(BroadcastOccurrence{msg, b.id, root.id, target.name});
                        }
                    } else if (b.opcode == "event_whenbroadcastreceived") {
                        received.push_back(getFieldValue(b, "BROADCAST_OPTION"));
                    }
                });
            });
        }

        for (const BroadcastOccurrence& occ : sent) {
            bool isReceived = false;
            for (const std::string& msg : received) {
                if (equalsIgnoreCase(occ.message, msg)) {
                    isReceived = true;
                    break;
                }
            }
            if (isReceived) continue;
            Issue iss;
            iss.finderName = "message_never_received";
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Medium;
            iss.actorName = occ.actorName;
            iss.scriptId = occ.scriptId;
            iss.blockId = occ.blockId;
            iss.hint = "The message '" + occ.message +
                       "' is sent, but never received by a when I receive block.";
            out.push_back(std::move(iss));
        }
    }
};

// ---------------------------------------------------------------------------
// MessageNeverSent
// ---------------------------------------------------------------------------

class MessageNeverSentFinder final : public IssueFinder {
public:
    std::string name() const override { return "message_never_sent"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<std::pair<std::string, std::string>> sentMessages; // actor, message
        struct ReceiveOccurrence {
            std::string message;
            std::string blockId;
            std::string scriptId;
            std::string actorName;
        };
        std::vector<ReceiveOccurrence> received;

        std::map<std::string, std::vector<std::string>> sayText;
        std::map<std::string, std::vector<std::string>> thinkText;
        std::map<std::string, std::vector<std::string>> touchedSprites;

        auto addActor = [](std::map<std::string, std::vector<std::string>>& map,
                           const std::string& text, const std::string& actor) {
            auto& actors = map[text];
            if (std::find(actors.begin(), actors.end(), actor) == actors.end()) {
                actors.push_back(actor);
            }
        };

        for (const Target& target : program.targets) {
            for (const Block* root : collectScriptRoots(target)) {
                bool proc = isProcedureRoot(*root);
                bool loose = isLooseRoot(*root);
                if (loose && ignoreLooseBlocks) continue;

                if (!proc && root->opcode == "event_whenbroadcastreceived" &&
                    !root->next.empty() && target.getBlock(root->next) != nullptr) {
                    received.push_back(ReceiveOccurrence{
                        getFieldValue(*root, "BROADCAST_OPTION"), root->id, root->id,
                        target.name});
                }

                std::string start = scriptBodyStart(*root);
                if (start.empty()) continue;
                walkReachableBlocks(target, start, [&](const Block& b) {
                    if (b.opcode == "event_broadcast" ||
                        b.opcode == "event_broadcastandwait") {
                        const Input* in = getInput(b, "BROADCAST_INPUT");
                        std::string msg;
                        if (in && literalMessageName(*in, msg)) {
                            sentMessages.emplace_back(target.name, msg);
                        }
                    } else if (b.opcode == "looks_say" || b.opcode == "looks_sayforsecs") {
                        const Input* in = getInput(b, "MESSAGE");
                        std::string text;
                        if (in && literalStringValue(*in, text)) {
                            addActor(sayText, text, target.name);
                        }
                    } else if (b.opcode == "looks_think" ||
                               b.opcode == "looks_thinkforsecs") {
                        const Input* in = getInput(b, "MESSAGE");
                        std::string text;
                        if (in && literalStringValue(*in, text)) {
                            addActor(thinkText, text, target.name);
                        }
                    } else if (b.opcode == "sensing_touchingobject") {
                        const Input* in = getInput(b, "TOUCHINGOBJECTMENU");
                        if (in && in->shadowType == 1 && !in->blockId.empty()) {
                            const Block* menu = target.getBlock(in->blockId);
                            if (menu) {
                                std::string sprite = getFieldValue(*menu, "TOUCHINGOBJECTMENU");
                                if (!sprite.empty() && sprite != "_mouse_" &&
                                    sprite != "_edge_") {
                                    addActor(touchedSprites, sprite, target.name);
                                }
                            }
                        }
                    }
                });
            }
        }

        auto spritesText = [](const std::vector<std::string>& actors) {
            std::string s;
            for (size_t i = 0; i < actors.size(); ++i) {
                if (i > 0) s += ", ";
                s += actors[i];
            }
            return s;
        };

        auto makeHint = [&](const std::string& messageText) {
            for (const auto& [text, actors] : sayText) {
                if (text.find(messageText) != std::string::npos) {
                    return "The message '" + messageText +
                           "' that is supposed to be received is never sent. You are using the "
                           "message as text in a say block in the following sprites: " +
                           spritesText(actors) +
                           ". Also use a broadcast block in these sprites.";
                }
            }
            for (const auto& [text, actors] : thinkText) {
                if (text.find(messageText) != std::string::npos) {
                    return "The message '" + messageText +
                           "' that is supposed to be received is never sent. You are using the "
                           "message as text in a think block in the following sprites: " +
                           spritesText(actors) +
                           ". Also use a broadcast block in these sprites.";
                }
            }
            for (const auto& [sprite, actors] : touchedSprites) {
                if (messageText.find(sprite) != std::string::npos) {
                    return "The message '" + messageText +
                           "' that is supposed to be received is never sent. You are using a "
                           "touching block for '" +
                           sprite + "' in the following sprites: " + spritesText(actors) +
                           ". Also use a broadcast block in these sprites.";
                }
            }
            return "The message '" + messageText +
                   "' that is supposed to be received is never sent. Therefore, this script "
                   "will never be triggered.";
        };

        for (const ReceiveOccurrence& occ : received) {
            bool isSent = false;
            for (const auto& sent : sentMessages) {
                if (equalsIgnoreCase(occ.message, sent.second)) {
                    isSent = true;
                    break;
                }
            }
            if (isSent) continue;
            Issue iss;
            iss.finderName = "message_never_sent";
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Medium;
            iss.actorName = occ.actorName;
            iss.scriptId = occ.scriptId;
            iss.blockId = occ.blockId;
            iss.hint = makeHint(occ.message);
            out.push_back(std::move(iss));
        }
    }
};

} // namespace

void registerBugsPart2(FinderList& out) {
    out.push_back(std::make_unique<HideWithoutShowFinder>());
    out.push_back(std::make_unique<IllegalParameterRefactorFinder>());
    out.push_back(std::make_unique<ImmediateDeleteCloneAfterBroadcastFinder>());
    out.push_back(std::make_unique<ImmediateStopAfterSayThinkFinder>());
    out.push_back(std::make_unique<InappropriateHandlerDeleteCloneFinder>());
    out.push_back(std::make_unique<InterruptedLoopSensingFinder>());
    out.push_back(std::make_unique<InvalidActorBlocksFinder>());
    out.push_back(std::make_unique<InvalidNumberStringFinder>());
    out.push_back(std::make_unique<KeySetPositionFinder>());
    out.push_back(std::make_unique<MessageAsLiteralFinder>());
    out.push_back(std::make_unique<MessageNeverReceivedFinder>());
    out.push_back(std::make_unique<MessageNeverSentFinder>());
}

} // namespace xyo::lint
