#include "registry.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {

namespace {

bool isEventRootOpcode(const std::string& opcode) {
    return isEventHat(opcode) || opcode == "control_start_as_clone";
}

bool isProcedureRootOpcode(const std::string& opcode) {
    return opcode == "procedures_definition";
}

bool isLooseRootOpcode(const std::string& opcode) {
    return !isEventRootOpcode(opcode) && !isProcedureRootOpcode(opcode);
}

template <typename Fn>
void forEachScriptRoot(const Program& program, bool ignoreLooseBlocks, Fn&& fn) {
    for (const auto& target : program.targets) {
        for (const auto& rootId : target.scripts) {
            const Block* root = target.getBlock(rootId);
            if (!root || root->shadow) continue;
            if (ignoreLooseBlocks && isLooseRootOpcode(root->opcode)) continue;
            fn(target, rootId, *root);
        }
    }
}

std::string trimCopy(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool isNumberLike(const std::string& s) {
    std::string t = trimCopy(s);
    if (t.empty()) return false;
    char* end = nullptr;
    std::strtod(t.c_str(), &end);
    return end && *end == '\0';
}

bool isNumericExprOpcode(const std::string& op) {
    static const std::unordered_set<std::string> kNum{
        "operator_add", "operator_subtract", "operator_multiply", "operator_divide",
        "operator_mod", "operator_random", "operator_round", "operator_length",
        "operator_mathop", "data_lengthoflist", "data_itemnumoflist",
        "sensing_timer", "sensing_dayssince2000", "sensing_current",
        "sensing_distanceto", "sensing_mousex", "sensing_mousey", "sensing_loudness",
        "sound_volume", "motion_xposition", "motion_yposition", "motion_direction",
        "looks_size", "videoSensing_videoOn", "music_getTempo",
        "detect_sound_volume", "detect_potentiometer", "detect_volume", "detect_lightness",
        "dump_energy", "detect_shaked_strength", "detect_gyro_roll_angle",
        "detect_gyro_pitch_angle", "detect_rotatex_angle", "detect_rotatey_angle",
        "detect_rotatez_angle", "detect_time", "rocky_detect_rgb", "rocky_detect_lightness",
        "rocky_detect_reflection", "rocky_detect_ir_reflection", "rocky_detect_grey",
        "detect_external_light", "detect_external_ultrasonic", "detect_external_linefollower",
        "detect_timer"
    };
    return kNum.count(op) > 0;
}

std::optional<std::string> shadowMenuField(const Target& target, const Block& stmt,
                                           const std::string& inputName,
                                           const std::string& fieldName) {
    const Input* in = getInput(stmt, inputName);
    if (!in || in->shadowType != 1 || in->blockId.empty()) return std::nullopt;
    const Block* menu = target.getBlock(in->blockId);
    if (!menu) return std::nullopt;
    auto it = menu->fields.find(fieldName);
    if (it == menu->fields.end()) return std::nullopt;
    return it->second.value;
}

std::optional<std::string> cloneChoiceName(const Target& target, const Block& stmt) {
    const Input* in = getInput(stmt, "CLONE_OPTION");
    if (!in) return std::nullopt;
    if (in->shadowType == 1 && !in->blockId.empty()) {
        const Block* menu = target.getBlock(in->blockId);
        if (!menu) return std::nullopt;
        auto it = menu->fields.find("CLONE_OPTION");
        if (it == menu->fields.end()) return std::nullopt;
        if (it->second.value == "_myself_") return target.name;
        return it->second.value;
    }
    return std::nullopt;
}

std::optional<std::string> eventBackdropName(const Block& b) {
    auto it = b.fields.find("BACKDROP");
    if (it != b.fields.end()) return it->second.value;
    it = b.fields.find("BACKDROP_OPTION");
    if (it != b.fields.end()) return it->second.value;
    return std::nullopt;
}

enum class ElementChoiceKind {
    MenuName,
    LiteralName,
    Next,
    Previous,
    Random,
    Numeric,
    Other
};

struct ElementChoice {
    ElementChoiceKind kind = ElementChoiceKind::Other;
    std::string name;
};

ElementChoice classifyBackdropChoice(const Target& target, const Block& stmt) {
    const Input* in = getInput(stmt, "BACKDROP");
    if (!in) return {};
    if (in->shadowType == 1 && !in->blockId.empty()) {
        const Block* menu = target.getBlock(in->blockId);
        if (menu) {
            std::string v = getFieldValue(*menu, "BACKDROP");
            if (v == "next backdrop") return {ElementChoiceKind::Next, {}};
            if (v == "previous backdrop") return {ElementChoiceKind::Previous, {}};
            if (v == "random backdrop") return {ElementChoiceKind::Random, {}};
            return {ElementChoiceKind::MenuName, v};
        }
    }
    if (in->isLiteral) {
        if (in->literalType >= 4 && in->literalType <= 8) {
            return {ElementChoiceKind::Numeric, {}};
        }
        if (in->literalType == 9 || in->literalType == 10 || in->literalType == 11) {
            if (isNumberLike(in->literalValue)) return {ElementChoiceKind::Numeric, {}};
            return {ElementChoiceKind::LiteralName, in->literalValue};
        }
        return {};
    }
    if (!in->blockId.empty()) {
        const Block* b = target.getBlock(in->blockId);
        if (!b) return {};
        if (isNumericExprOpcode(b->opcode)) return {ElementChoiceKind::Numeric, {}};
        return {};
    }
    return {};
}

bool isMousePositionInput(const Target& target, const Block& stmt, const std::string& inputName) {
    const Input* in = getInput(stmt, inputName);
    if (!in) return false;
    if (in->shadowType == 1 && !in->blockId.empty()) {
        const Block* menu = target.getBlock(in->blockId);
        if (menu) {
            std::string v = getFieldValue(*menu, inputName);
            return v == "_mouse_";
        }
    }
    if (in->isLiteral) {
        if (in->literalType == 9 || in->literalType == 10 || in->literalType == 11) {
            return in->literalValue == "_mouse_" || in->literalValue == "mouse-pointer";
        }
        return false;
    }
    return false;
}

std::string statementStartId(const Block& root) {
    if (isEventRootOpcode(root.opcode) || isProcedureRootOpcode(root.opcode)) {
        return root.next;
    }
    return root.id;
}

// ---------------------------------------------------------------------------
// MissingAsk
// ---------------------------------------------------------------------------

class MissingAskFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_ask"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        struct AnswerHit {
            std::string actor;
            std::string scriptId;
            std::string blockId;
        };
        std::vector<AnswerHit> answers;
        bool askUsed = false;

        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block&) {
            walkScript(t, rootId, [&](const Block& b) {
                if (b.opcode == "sensing_askandwait") askUsed = true;
                else if (b.opcode == "sensing_answer") {
                    answers.push_back({t.name, rootId, b.id});
                }
            });
        });

        if (askUsed) return;
        for (const auto& a : answers) {
            Issue iss;
            iss.finderName = name();
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Medium;
            iss.actorName = a.actor;
            iss.scriptId = a.scriptId;
            iss.blockId = a.blockId;
            iss.hint = "An answer reporter is used without any ask and wait block.";
            out.push_back(std::move(iss));
        }
    }
};

// ---------------------------------------------------------------------------
// MissingBackdropSwitch
// ---------------------------------------------------------------------------

class MissingBackdropSwitchFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_backdrop_switch"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<std::string> switchedNames;
        bool nextRandomPrevious = false;

        struct SwitchEvent {
            std::string actor;
            std::string scriptId;
            std::string blockId;
            std::string backdrop;
        };
        std::vector<SwitchEvent> received;

        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block& root) {
            if (root.opcode == "event_whenbackdropswitchesto") {
                bool hasBody = !root.next.empty() && t.getBlock(root.next) != nullptr;
                if (hasBody) {
                    auto nameOpt = eventBackdropName(root);
                    received.push_back({t.name, rootId, root.id, nameOpt.value_or("")});
                }
            }
            walkScript(t, rootId, [&](const Block& b) {
                if (b.opcode == "looks_nextbackdrop") {
                    nextRandomPrevious = true;
                } else if (b.opcode == "looks_switchbackdropto" ||
                           b.opcode == "looks_switchbackdroptoandwait") {
                    ElementChoice c = classifyBackdropChoice(t, b);
                    switch (c.kind) {
                        case ElementChoiceKind::MenuName:
                        case ElementChoiceKind::LiteralName:
                            switchedNames.insert(c.name);
                            break;
                        case ElementChoiceKind::Next:
                        case ElementChoiceKind::Previous:
                        case ElementChoiceKind::Random:
                        case ElementChoiceKind::Numeric:
                            nextRandomPrevious = true;
                            break;
                        case ElementChoiceKind::Other:
                            break;
                    }
                }
            });
        });

        if (nextRandomPrevious) return;

        for (const auto& ev : received) {
            if (switchedNames.count(ev.backdrop)) continue;
            Issue iss;
            iss.finderName = name();
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Medium;
            iss.actorName = ev.actor;
            iss.scriptId = ev.scriptId;
            iss.blockId = ev.blockId;
            iss.hint = "Backdrop \"" + ev.backdrop + "\" is never selected by a switch backdrop block.";
            out.push_back(std::move(iss));
        }
    }
};

// ---------------------------------------------------------------------------
// MissingCloneCall
// ---------------------------------------------------------------------------

class MissingCloneCallFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_clone_call"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<std::string> clonedActors;
        std::set<std::string> actorsWithCloneHandlerScripts;
        struct Handler {
            std::string actor;
            std::string scriptId;
            std::string blockId;
        };
        std::vector<Handler> handlers;

        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block& root) {
            if (root.opcode == "control_start_as_clone") {
                bool hasBody = !root.next.empty() && t.getBlock(root.next) != nullptr;
                if (hasBody) {
                    actorsWithCloneHandlerScripts.insert(t.name);
                    handlers.push_back({t.name, rootId, root.id});
                }
            }
            walkScript(t, rootId, [&](const Block& b) {
                if (b.opcode != "control_create_clone_of") return;
                auto nameOpt = cloneChoiceName(t, b);
                if (nameOpt) clonedActors.insert(*nameOpt);
            });
        });

        for (const auto& h : handlers) {
            if (clonedActors.count(h.actor)) continue;
            Issue iss;
            iss.finderName = name();
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Medium;
            iss.actorName = h.actor;
            iss.scriptId = h.scriptId;
            iss.blockId = h.blockId;
            iss.hint = "A clone start handler exists but this sprite is never cloned.";
            out.push_back(std::move(iss));
        }
    }
};

// ---------------------------------------------------------------------------
// MissingCloneInitialization
// ---------------------------------------------------------------------------

class MissingCloneInitializationFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_clone_initialization"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<std::string> clonedActors;
        std::set<std::string> initializedActors;
        struct CloneCall {
            std::string actor;
            std::string scriptId;
            std::string blockId;
            std::string targetName;
        };
        std::vector<CloneCall> cloneCalls;

        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block& root) {
            if (root.opcode == "control_start_as_clone" ||
                root.opcode == "event_whenthisspriteclicked") {
                initializedActors.insert(t.name);
            }
            walkScript(t, rootId, [&](const Block& b) {
                if (b.opcode != "control_create_clone_of") return;
                auto nameOpt = cloneChoiceName(t, b);
                if (!nameOpt) return;
                clonedActors.insert(*nameOpt);
                cloneCalls.push_back({t.name, rootId, b.id, *nameOpt});
            });
        });

        std::set<std::string> uninitialized;
        for (const auto& actor : clonedActors) {
            if (!initializedActors.count(actor)) uninitialized.insert(actor);
        }
        if (uninitialized.empty()) return;

        for (const auto& call : cloneCalls) {
            if (!uninitialized.count(call.targetName)) continue;
            Issue iss;
            iss.finderName = name();
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Low;
            iss.actorName = call.actor;
            iss.scriptId = call.scriptId;
            iss.blockId = call.blockId;
            iss.hint = "Clones of \"" + call.targetName +
                       "\" are created but no clone or sprite-click handler initializes them.";
            out.push_back(std::move(iss));
        }
    }
};

// ---------------------------------------------------------------------------
// MissingEraseAll / MissingPenDown / MissingPenUp
// ---------------------------------------------------------------------------

struct PenUsageHit {
    std::string actor;
    std::string scriptId;
    std::string blockId;
};

class MissingEraseAllFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_erase_all"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        bool penDownSeen = false;
        bool penClearSeen = false;
        std::vector<PenUsageHit> penDowns;

        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block&) {
            walkScript(t, rootId, [&](const Block& b) {
                if (b.opcode == "pen_penDown") {
                    penDownSeen = true;
                    penDowns.push_back({t.name, rootId, b.id});
                } else if (b.opcode == "pen_clear") {
                    penClearSeen = true;
                }
            });
        });

        if (!penDownSeen || penClearSeen) return;
        for (const auto& h : penDowns) {
            Issue iss;
            iss.finderName = name();
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::Low;
            iss.actorName = h.actor;
            iss.scriptId = h.scriptId;
            iss.blockId = h.blockId;
            iss.hint = "Pen drawing is used without ever clearing the pen layer.";
            out.push_back(std::move(iss));
        }
    }
};

class MissingPenDownFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_pen_down"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            bool penUpSeen = false;
            bool penDownSeen = false;
            std::vector<PenUsageHit> penUps;
            for (const auto& rootId : target.scripts) {
                const Block* root = target.getBlock(rootId);
                if (!root || root->shadow) continue;
                if (ignoreLooseBlocks && isLooseRootOpcode(root->opcode)) continue;
                walkScript(target, rootId, [&](const Block& b) {
                    if (b.opcode == "pen_penUp") {
                        penUpSeen = true;
                        penUps.push_back({target.name, rootId, b.id});
                    } else if (b.opcode == "pen_penDown") {
                        penDownSeen = true;
                    }
                });
            }
            if (!penUpSeen || penDownSeen) continue;
            for (const auto& h : penUps) {
                Issue iss;
                iss.finderName = name();
                iss.type = IssueType::Bug;
                iss.severity = IssueSeverity::Medium;
                iss.actorName = h.actor;
                iss.scriptId = h.scriptId;
                iss.blockId = h.blockId;
                iss.hint = "Pen up is used but pen down is never used in this sprite.";
                out.push_back(std::move(iss));
            }
        }
    }
};

class MissingPenUpFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_pen_up"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            bool penUpSeen = false;
            bool penDownSeen = false;
            std::vector<PenUsageHit> penDowns;
            for (const auto& rootId : target.scripts) {
                const Block* root = target.getBlock(rootId);
                if (!root || root->shadow) continue;
                if (ignoreLooseBlocks && isLooseRootOpcode(root->opcode)) continue;
                walkScript(target, rootId, [&](const Block& b) {
                    if (b.opcode == "pen_penDown") {
                        penDownSeen = true;
                        penDowns.push_back({target.name, rootId, b.id});
                    } else if (b.opcode == "pen_penUp") {
                        penUpSeen = true;
                    }
                });
            }
            if (!penDownSeen || penUpSeen) continue;
            for (const auto& h : penDowns) {
                Issue iss;
                iss.finderName = name();
                iss.type = IssueType::Bug;
                iss.severity = IssueSeverity::Medium;
                iss.actorName = h.actor;
                iss.scriptId = h.scriptId;
                iss.blockId = h.blockId;
                iss.hint = "Pen down is used but pen up is never used in this sprite.";
                out.push_back(std::move(iss));
            }
        }
    }
};

// ---------------------------------------------------------------------------
// MissingLoopMousePosition
// ---------------------------------------------------------------------------

class MissingLoopMousePositionFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_loop_mouse_position"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block& root) {
            if (root.opcode != "event_whenflagclicked" && root.opcode != "control_start_as_clone") return;
            Analyzer an{t, out, rootId};
            an.visitStmtChain(root.next);
        });
    }

private:
    struct Analyzer {
        const Target& target;
        std::vector<Issue>& out;
        std::string scriptId;
        bool insideLoop = false;
        bool inMotionWithoutLoop = false;

        void addIssue(const Block& b, const std::string& hint) {
            Issue iss;
            iss.finderName = "missing_loop_mouse_position";
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::High;
            iss.actorName = target.name;
            iss.scriptId = scriptId;
            iss.blockId = b.id;
            iss.hint = hint;
            out.push_back(std::move(iss));
        }

        void visitInput(const Input& in) {
            if (in.isLiteral) return;
            if (in.blockId.empty()) return;
            const Block* b = target.getBlock(in.blockId);
            if (b) visitExpr(*b);
        }

        void visitExpr(const Block& b) {
            if (b.opcode == "sensing_mousex" || b.opcode == "sensing_mousey") {
                if (inMotionWithoutLoop) {
                    addIssue(b, "Mouse position is read in a motion block outside a forever or until loop; "
                                "the position will not update while the script runs.");
                }
                return;
            }
            for (const auto& [name, in] : b.inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                visitInput(in);
            }
        }

        void visitInputs(const Block& b) {
            for (const auto& [name, in] : b.inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                visitInput(in);
            }
        }

        void visitSubstack(const Block& b, const std::string& key) {
            const Input* in = getInput(b, key);
            if (!in || in->blockId.empty()) return;
            visitStmtChain(in->blockId);
        }

        void visitStmtChain(const std::string& firstId) {
            std::unordered_set<std::string> visited;
            std::string id = firstId;
            while (!id.empty() && visited.insert(id).second) {
                const Block* b = target.getBlock(id);
                if (!b || b->shadow) break;
                visitStmt(*b);
                id = b->next;
            }
        }

        void visitStmt(const Block& b) {
            const std::string& op = b.opcode;
            if (op == "control_forever" || op == "control_repeat_until") {
                bool wasInside = insideLoop;
                insideLoop = true;
                visitInputs(b);
                visitSubstack(b, "SUBSTACK");
                insideLoop = wasInside;
                return;
            }
            if (op == "motion_setx" || op == "motion_sety" ||
                op == "motion_gotoxy" || op == "motion_glidesecstoxy") {
                if (!insideLoop) inMotionWithoutLoop = true;
                visitInputs(b);
                inMotionWithoutLoop = false;
                return;
            }
            if (op == "motion_pointtowards") {
                if (!insideLoop && isMousePositionInput(target, b, "TOWARDS")) {
                    addIssue(b, "Point towards mouse outside a loop only reads the mouse position once.");
                }
                visitInputs(b);
                return;
            }
            if (op == "motion_goto" || op == "motion_glideto") {
                if (!insideLoop && isMousePositionInput(target, b, "TO")) {
                    addIssue(b, "Moving towards mouse outside a loop only reads the mouse position once.");
                }
                visitInputs(b);
                return;
            }
            visitInputs(b);
            visitSubstack(b, "SUBSTACK");
            visitSubstack(b, "SUBSTACK2");
        }
    };
};

// ---------------------------------------------------------------------------
// MissingLoopSensing
// ---------------------------------------------------------------------------

class MissingLoopSensingFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_loop_sensing"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block& root) {
            if (root.opcode != "event_whenflagclicked" && root.opcode != "control_start_as_clone") return;
            Analyzer an{t, out, rootId};
            an.visitStmtChain(root.next);
        });
    }

private:
    static bool isLoopSensingOpcode(const std::string& op) {
        return op == "sensing_keypressed" ||
               op == "sensing_touchingobject" ||
               op == "sensing_mousedown" ||
               op == "sensing_coloristouchingcolor" ||
               op == "sensing_touchingcolor" ||
               op == "sensing_distanceto" ||
               op == "videoSensing_videoOn";
    }

    static bool isFixedSensingProperty(const std::string& prop) {
        return prop == "y position" || prop == "x position" || prop == "direction" ||
               prop == "costume #" || prop == "costume name" || prop == "size" ||
               prop == "volume" || prop == "backdrop name" || prop == "backdrop #";
    }

    struct Analyzer {
        const Target& target;
        std::vector<Issue>& out;
        std::string scriptId;
        int loopDepth = 0;
        bool inCondition = false;
        bool insideEquals = false;
        bool hasVariable = false;
        bool afterWaitUntil = false;
        bool afterAskAndWait = false;

        void addIssue(const Block& b, const std::string& hint) {
            Issue iss;
            iss.finderName = "missing_loop_sensing";
            iss.type = IssueType::Bug;
            iss.severity = IssueSeverity::High;
            iss.actorName = target.name;
            iss.scriptId = scriptId;
            iss.blockId = b.id;
            iss.hint = hint;
            out.push_back(std::move(iss));
        }

        void visitInput(const Input& in);

        void visitExpr(const Block& b) {
            const std::string& op = b.opcode;
            if (isLoopSensingOpcode(op)) {
                if (inCondition && !afterWaitUntil && !afterAskAndWait) {
                    addIssue(b, "A one-time condition check is used where continuous sensing in a loop is expected.");
                }
                return;
            }
            if (op == "operator_equals") {
                if (inCondition && !afterWaitUntil && !afterAskAndWait) insideEquals = true;
                for (const auto& [name, in] : b.inputs) {
                    (void)name;
                    visitInput(in);
                }
                if (hasVariable) {
                    addIssue(b, "An equality condition checks a variable only once outside a loop.");
                    hasVariable = false;
                }
                insideEquals = false;
                return;
            }
            if (op == "data_itemoflist" || op == "data_variable") {
                if (insideEquals) hasVariable = true;
                return;
            }
            if (op == "sensing_of") {
                std::string prop = getFieldValue(b, "PROPERTY");
                if (insideEquals && !isFixedSensingProperty(prop)) hasVariable = true;
                for (const auto& [name, in] : b.inputs) {
                    (void)name;
                    visitInput(in);
                }
                return;
            }
            for (const auto& [name, in] : b.inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                visitInput(in);
            }
        }

        void visitSubstack(const Block& b, const std::string& key) {
            const Input* in = getInput(b, key);
            if (!in || in->blockId.empty()) return;
            visitStmtChain(in->blockId);
        }

        void visitStmtChain(const std::string& firstId) {
            std::unordered_set<std::string> visited;
            std::string id = firstId;
            while (!id.empty() && visited.insert(id).second) {
                const Block* b = target.getBlock(id);
                if (!b || b->shadow) break;
                visitStmt(*b);
                id = b->next;
            }
        }

        void visitStmt(const Block& b) {
            const std::string& op = b.opcode;
            if (op == "control_forever") {
                ++loopDepth;
                visitSubstack(b, "SUBSTACK");
                --loopDepth;
                return;
            }
            if (op == "control_repeat_until") {
                ++loopDepth;
                for (const auto& [name, in] : b.inputs) {
                    if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                    visitInput(in);
                }
                visitSubstack(b, "SUBSTACK");
                --loopDepth;
                return;
            }
            if (op == "control_if" || op == "control_if_else") {
                if (loopDepth == 0) {
                    inCondition = true;
                    const Input* cond = getInput(b, "CONDITION");
                    if (cond) visitInput(*cond);
                    inCondition = false;
                }
                visitSubstack(b, "SUBSTACK");
                if (op == "control_if_else") visitSubstack(b, "SUBSTACK2");
                return;
            }
            if (op == "control_wait_until") {
                afterWaitUntil = true;
                const Input* cond = getInput(b, "CONDITION");
                if (cond) visitInput(*cond);
                return;
            }
            if (op == "sensing_askandwait") {
                afterAskAndWait = true;
                const Input* q = getInput(b, "QUESTION");
                if (q) visitInput(*q);
                return;
            }
            for (const auto& [name, in] : b.inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                visitInput(in);
            }
            visitSubstack(b, "SUBSTACK");
            visitSubstack(b, "SUBSTACK2");
        }
    };

};

void MissingLoopSensingFinder::Analyzer::visitInput(const Input& in) {
    if (in.isLiteral) {
        if (in.literalType == 12 && insideEquals) hasVariable = true;
        return;
    }
    if (in.blockId.empty()) return;
    const Block* b = target.getBlock(in.blockId);
    if (b) visitExpr(*b);
}

// ---------------------------------------------------------------------------
// MissingResource
// ---------------------------------------------------------------------------

class MissingResourceFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_resource"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<std::string> backdrops;
        std::set<std::string> stageSounds;
        if (const Target* stage = program.stage()) {
            for (const auto& c : stage->costumes) backdrops.insert(c.name);
            for (const auto& s : stage->sounds) stageSounds.insert(s.name);
        }

        for (const auto& target : program.targets) {
            std::set<std::string> images;
            std::set<std::string> sounds;
            for (const auto& c : target.costumes) images.insert(c.name);
            for (const auto& s : target.sounds) sounds.insert(s.name);

            auto addIssue = [&](const Block& b, const std::string& rootId, const std::string& hint) {
                Issue iss;
                iss.finderName = name();
                iss.type = IssueType::Bug;
                iss.severity = IssueSeverity::Low;
                iss.actorName = target.name;
                iss.scriptId = rootId;
                iss.blockId = b.id;
                iss.hint = hint;
                out.push_back(std::move(iss));
            };

            for (const auto& rootId : target.scripts) {
                const Block* root = target.getBlock(rootId);
                if (!root || root->shadow) continue;
                if (ignoreLooseBlocks && isLooseRootOpcode(root->opcode)) continue;
                walkScript(target, rootId, [&](const Block& b) {
                    const std::string& op = b.opcode;
                    if (op == "looks_switchcostumeto") {
                        auto choice = shadowMenuField(target, b, "COSTUME", "COSTUME");
                        if (choice && !images.count(*choice)) {
                            addIssue(b, rootId, "Costume \"" + *choice + "\" does not exist on this sprite.");
                        }
                    } else if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait") {
                        auto choice = shadowMenuField(target, b, "BACKDROP", "BACKDROP");
                        if (choice && *choice != "next backdrop" && *choice != "previous backdrop" &&
                            *choice != "random backdrop" && !backdrops.count(*choice)) {
                            addIssue(b, rootId, "Backdrop \"" + *choice + "\" does not exist on the stage.");
                        }
                    } else if (op == "sound_play" || op == "sound_playuntildone") {
                        auto choice = shadowMenuField(target, b, "SOUND_MENU", "SOUND_MENU");
                        if (choice && !sounds.count(*choice) && !stageSounds.count(*choice)) {
                            addIssue(b, rootId, "Sound \"" + *choice + "\" does not exist on this sprite or the stage.");
                        }
                    } else if (op == "event_whenbackdropswitchesto") {
                        auto nameOpt = eventBackdropName(b);
                        if (nameOpt && !backdrops.count(*nameOpt)) {
                            addIssue(b, rootId, "Backdrop \"" + *nameOpt + "\" does not exist on the stage.");
                        }
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// MissingTerminationCondition
// ---------------------------------------------------------------------------

class MissingTerminationConditionFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_termination"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachScriptRoot(program, ignoreLooseBlocks, [&](const Target& t, const std::string& rootId, const Block&) {
            walkScript(t, rootId, [&](const Block& b) {
                if (b.opcode != "control_repeat_until") return;
                const Input* cond = getInput(b, "CONDITION");
                bool unspecified = !cond || (cond->blockId.empty() && !cond->isLiteral);
                if (!unspecified) return;
                Issue iss;
                iss.finderName = name();
                iss.type = IssueType::Bug;
                iss.severity = IssueSeverity::Medium;
                iss.actorName = t.name;
                iss.scriptId = rootId;
                iss.blockId = b.id;
                iss.hint = "Repeat until has no termination condition and will loop forever.";
                out.push_back(std::move(iss));
            });
        });
    }
};

// ---------------------------------------------------------------------------
// MissingInitialization
// ---------------------------------------------------------------------------

struct DefKey {
    enum class Kind { Var, List, Attr, Param, Answer };

    Kind kind = Kind::Var;
    std::string owner;
    std::string name;
    std::string param;

    bool operator==(const DefKey& o) const {
        return kind == o.kind && owner == o.owner && name == o.name && param == o.param;
    }
    bool operator!=(const DefKey& o) const { return !(*this == o); }
    bool operator<(const DefKey& o) const {
        if (kind != o.kind) return kind < o.kind;
        if (owner != o.owner) return owner < o.owner;
        if (name != o.name) return name < o.name;
        return param < o.param;
    }
};

bool containsCloudPrefix(const std::string& s) {
    return s.find("\xE2\x98\x81") != std::string::npos;
}

std::string attrDisplayName(const DefKey& d) {
    if (d.name == "pos_x") return "x position";
    if (d.name == "pos_y") return "y position";
    if (d.name == "rotation") return "direction";
    if (d.name == "rotation_style") return "rotation style";
    if (d.name == "size") return "size";
    if (d.name == "visibility") return "visibility";
    if (d.name == "graphic_effect") return d.param.empty() ? "graphic effect" : "graphic effect " + d.param;
    if (d.name == "sound_effect") return d.param.empty() ? "sound effect" : "sound effect " + d.param;
    if (d.name == "volume") return "volume";
    if (d.name == "layer") return "layer";
    if (d.name == "costume") return "costume";
    if (d.name == "backdrop") return "backdrop";
    if (d.name == "timer") return "timer";
    if (d.name == "sound_state") return "sound state";
    if (d.name == "drag_mode") return "drag mode";
    if (d.name == "video_state") return "video state";
    if (d.name == "video_transparency") return "video transparency";
    return d.name;
}

class UsageScanner {
public:
    const Program& program;
    const Target& target;
    std::string actor;
    std::string scriptId;
    std::vector<DefKey> defs;
    std::vector<DefKey> uses;
    std::unordered_set<std::string> visitedBlocks;

    UsageScanner(const Program& p, const Target& t, std::string actorName, std::string script)
        : program(p), target(t), actor(std::move(actorName)), scriptId(std::move(script)) {}

    std::string stageActor() const {
        if (target.isStage) return target.name;
        if (!program.targets.empty()) return program.targets.front().name;
        return target.name;
    }

    void addDef(const DefKey& d) {
        if (std::find(defs.begin(), defs.end(), d) == defs.end()) defs.push_back(d);
    }

    void addUse(const DefKey& d) {
        if (std::find(uses.begin(), uses.end(), d) == uses.end()) uses.push_back(d);
    }

    DefKey attr(const std::string& type, const std::string& owner, const std::string& param = "") const {
        return DefKey{DefKey::Kind::Attr, owner, type, param};
    }

    DefKey varKey(const std::string& id, const std::string& fallbackName) const {
        const Target* found = nullptr;
        const Variable* var = nullptr;
        auto lookupTarget = [&](const Target& t) {
            if (!id.empty()) {
                auto it = t.variables.find(id);
                if (it != t.variables.end()) {
                    found = &t;
                    var = &it->second;
                    return true;
                }
            }
            return false;
        };
        if (lookupTarget(target)) {
            return DefKey{DefKey::Kind::Var, found->name, var->name.empty() ? fallbackName : var->name, ""};
        }
        if (const Target* st = program.stage()) {
            if (lookupTarget(*st)) {
                return DefKey{DefKey::Kind::Var, found->name, var->name.empty() ? fallbackName : var->name, ""};
            }
        }
        for (const auto& t : program.targets) {
            if (lookupTarget(t)) {
                return DefKey{DefKey::Kind::Var, found->name, var->name.empty() ? fallbackName : var->name, ""};
            }
        }
        // Fallback by name across scope like LitterBox's symbol table.
        auto byName = [&](const Target& t) -> std::optional<DefKey> {
            if (!fallbackName.empty()) {
                for (const auto& [vid, v] : t.variables) {
                    (void)vid;
                    if (v.name == fallbackName) {
                        return DefKey{DefKey::Kind::Var, t.name, v.name, ""};
                    }
                }
            }
            return std::nullopt;
        };
        if (auto k = byName(target)) return *k;
        if (const Target* st = program.stage()) {
            if (auto k = byName(*st)) return *k;
        }
        return DefKey{DefKey::Kind::Var, "Stage", fallbackName, ""};
    }

    DefKey varField(const Block& b) const {
        return varKey(getFieldId(b, "VARIABLE"), getFieldValue(b, "VARIABLE"));
    }

    DefKey listKey(const std::string& id, const std::string& fallbackName) const {
        const Target* found = nullptr;
        const ScratchList* lst = nullptr;
        auto lookupTarget = [&](const Target& t) {
            if (!id.empty()) {
                auto it = t.lists.find(id);
                if (it != t.lists.end()) {
                    found = &t;
                    lst = &it->second;
                    return true;
                }
            }
            return false;
        };
        if (lookupTarget(target)) {
            return DefKey{DefKey::Kind::List, found->name, lst->name.empty() ? fallbackName : lst->name, ""};
        }
        if (const Target* st = program.stage()) {
            if (lookupTarget(*st)) {
                return DefKey{DefKey::Kind::List, found->name, lst->name.empty() ? fallbackName : lst->name, ""};
            }
        }
        for (const auto& t : program.targets) {
            if (lookupTarget(t)) {
                return DefKey{DefKey::Kind::List, found->name, lst->name.empty() ? fallbackName : lst->name, ""};
            }
        }
        auto byName = [&](const Target& t) -> std::optional<DefKey> {
            if (!fallbackName.empty()) {
                for (const auto& [lid, l] : t.lists) {
                    (void)lid;
                    if (l.name == fallbackName) {
                        return DefKey{DefKey::Kind::List, t.name, l.name, ""};
                    }
                }
            }
            return std::nullopt;
        };
        if (auto k = byName(target)) return *k;
        if (const Target* st = program.stage()) {
            if (auto k = byName(*st)) return *k;
        }
        return DefKey{DefKey::Kind::List, "Stage", fallbackName, ""};
    }

    DefKey listField(const Block& b) const {
        return listKey(getFieldId(b, "LIST"), getFieldValue(b, "LIST"));
    }

    DefKey paramKey(const std::string& name) const {
        return DefKey{DefKey::Kind::Param, "", name, scriptId};
    }

    DefKey answerKey() const {
        return DefKey{DefKey::Kind::Answer, "", "answer", ""};
    }

    static std::string normalizeGraphicEffect(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        static const std::unordered_set<std::string> known{
            "color", "ghost", "brightness", "whirl", "fisheye", "pixelate", "mosaic"
        };
        if (known.count(s)) return s;
        return "";
    }

    static std::string normalizeSoundEffect(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (s.rfind("pan", 0) == 0) return "pan left/right";
        if (s.rfind("pitch", 0) == 0) return "pitch";
        return "";
    }

    void scanInput(const Input& in) {
        if (in.isLiteral) {
            if (in.literalType == 12) addUse(varKey(in.literalId, in.literalValue));
            else if (in.literalType == 13) addUse(listKey(in.literalId, in.literalValue));
            return;
        }
        if (!in.blockId.empty()) {
            const Block* b = target.getBlock(in.blockId);
            if (b) scanExprBlock(*b);
        }
    }

    void scanAllInputs(const Block& b, bool skipSubstacks = true) {
        for (const auto& [name, in] : b.inputs) {
            if (skipSubstacks && (name == "SUBSTACK" || name == "SUBSTACK2")) continue;
            scanInput(in);
        }
    }

    void scanSensingOf(const Block& b) {
        const std::string prop = getFieldValue(b, "PROPERTY");
        static const std::unordered_set<std::string> fixedProps{
            "y position", "x position", "direction", "size", "volume",
            "backdrop name", "backdrop #", "costume #", "costume name"
        };
        bool isFixed = fixedProps.count(prop) > 0;
        std::string ownerStr;
        bool hasOwner = false;
        const Input* objIn = getInput(b, "OBJECT");
        if (objIn) {
            if (objIn->shadowType == 1 && !objIn->blockId.empty()) {
                const Block* menu = target.getBlock(objIn->blockId);
                if (menu) {
                    auto it = menu->fields.find("OBJECT");
                    if (it != menu->fields.end()) {
                        ownerStr = it->second.value;
                        hasOwner = true;
                    }
                }
            }
        }
        if (isFixed) {
            if (hasOwner) {
                if (prop == "x position") addUse(attr("pos_x", ownerStr));
                else if (prop == "y position") addUse(attr("pos_y", ownerStr));
                else if (prop == "size") addUse(attr("size", ownerStr));
                else if (prop == "direction") addUse(attr("rotation", ownerStr));
                else if (prop == "costume #" || prop == "costume name") addUse(attr("costume", ownerStr));
                else if (prop == "volume") addUse(attr("volume", ownerStr));
                else if (prop == "backdrop name" || prop == "backdrop #") addUse(attr("backdrop", stageActor()));
            }
        } else {
            if (hasOwner) addUse(DefKey{DefKey::Kind::Var, ownerStr, prop, ""});
            else addUse(DefKey{DefKey::Kind::Var, actor, prop, ""});
        }
        if (objIn && !(objIn->shadowType == 1 && !objIn->blockId.empty()) && !objIn->isLiteral) {
            scanInput(*objIn);
        }
    }

    void scanExprBlock(const Block& b) {
        if (!visitedBlocks.insert(b.id).second) return;
        const std::string& op = b.opcode;

        if (op == "data_variable") {
            addUse(varField(b));
            return;
        }
        if (op == "data_itemoflist" || op == "data_itemnumoflist" ||
            op == "data_listcontainsitem" || op == "data_lengthoflist") {
            addUse(listField(b));
            scanAllInputs(b);
            return;
        }
        if (op == "sensing_answer") {
            addUse(answerKey());
            return;
        }
        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
            addUse(paramKey(getFieldValue(b, "VALUE")));
            return;
        }
        if (op == "sensing_of") {
            scanSensingOf(b);
            return;
        }
        if (op == "sensing_timer") {
            addUse(attr("timer", stageActor()));
            return;
        }
        if (op == "motion_xposition") {
            addUse(attr("pos_x", actor));
            return;
        }
        if (op == "motion_yposition") {
            addUse(attr("pos_y", actor));
            return;
        }
        if (op == "motion_direction") {
            addUse(attr("rotation", actor));
            return;
        }
        if (op == "looks_costumenumbername") {
            addUse(attr("costume", actor));
            return;
        }
        if (op == "looks_backdropnumbername") {
            addUse(attr("backdrop", stageActor()));
            return;
        }
        if (op == "looks_size") {
            addUse(attr("size", actor));
            return;
        }
        if (op == "sound_volume") {
            addUse(attr("volume", actor));
            return;
        }
        if (op == "videoSensing_videoOn") {
            addUse(attr("video_state", stageActor()));
            scanAllInputs(b);
            return;
        }
        if (op == "sensing_distanceto") {
            addUse(attr("pos_x", actor));
            addUse(attr("pos_y", actor));
            scanAllInputs(b);
            return;
        }
        if (op == "sensing_touchingobject") {
            auto menu = shadowMenuField(target, b, "TOUCHINGOBJECTMENU", "TOUCHINGOBJECTMENU");
            if (menu && *menu != "_mouse_" && *menu != "_edge_") {
                addUse(attr("visibility", actor));
            }
            scanAllInputs(b);
            return;
        }
        scanAllInputs(b);
    }

    void scanStatement(const Block& b) {
        const std::string& op = b.opcode;
        if (op == "data_setvariableto") {
            addDef(varField(b));
        } else if (op == "data_changevariableby") {
            DefKey v = varField(b);
            addDef(v);
            addUse(v);
        } else if (op == "data_addtolist") {
            DefKey l = listField(b);
            addDef(l);
            addUse(l);
        } else if (op == "data_deletealloflist") {
            addDef(listField(b));
        } else if (op == "data_deleteoflist") {
            DefKey l = listField(b);
            addDef(l);
            addUse(l);
        } else if (op == "data_insertatlist") {
            DefKey l = listField(b);
            addDef(l);
            addUse(l);
        } else if (op == "data_replaceitemoflist") {
            DefKey l = listField(b);
            addDef(l);
            addUse(l);
        } else if (op == "looks_show" || op == "looks_hide") {
            addDef(attr("visibility", actor));
        } else if (op == "looks_say" || op == "looks_sayforsecs" ||
                   op == "looks_think" || op == "looks_thinkforsecs") {
            addUse(attr("visibility", actor));
        } else if (op == "looks_switchcostumeto") {
            addDef(attr("costume", actor));
        } else if (op == "looks_nextcostume") {
            DefKey a = attr("costume", actor);
            addDef(a);
            addUse(a);
        } else if (op == "looks_setsizeto") {
            addDef(attr("size", actor));
        } else if (op == "looks_changesizeby") {
            DefKey a = attr("size", actor);
            addDef(a);
            addUse(a);
        } else if (op == "looks_gotofrontback") {
            addDef(attr("layer", actor));
        } else if (op == "looks_goforwardbackwardlayers") {
            DefKey a = attr("layer", actor);
            addDef(a);
            addUse(a);
        } else if (op == "looks_cleargraphiceffects") {
            addDef(attr("graphic_effect", actor));
            for (const char* e : {"color", "ghost", "brightness", "whirl", "fisheye", "pixelate", "mosaic"}) {
                addDef(attr("graphic_effect", actor, e));
            }
        } else if (op == "looks_changeeffectby") {
            std::string eff = normalizeGraphicEffect(getFieldValue(b, "EFFECT"));
            DefKey a = attr("graphic_effect", actor, eff);
            addDef(a);
            addUse(a);
        } else if (op == "looks_seteffectto") {
            std::string eff = normalizeGraphicEffect(getFieldValue(b, "EFFECT"));
            addDef(attr("graphic_effect", actor, eff));
        } else if (op == "sound_cleareffects") {
            addDef(attr("sound_effect", actor));
            addDef(attr("sound_effect", actor, "pan left/right"));
            addDef(attr("sound_effect", actor, "pitch"));
        } else if (op == "sound_changeeffectby") {
            std::string eff = normalizeSoundEffect(getFieldValue(b, "EFFECT"));
            DefKey a = attr("sound_effect", actor, eff);
            addDef(a);
            addUse(a);
        } else if (op == "sound_seteffectto") {
            std::string eff = normalizeSoundEffect(getFieldValue(b, "EFFECT"));
            addDef(attr("sound_effect", actor, eff));
        } else if (op == "sound_setvolumeto") {
            addDef(attr("volume", actor));
        } else if (op == "sound_changevolumeby") {
            DefKey a = attr("volume", actor);
            addDef(a);
            addUse(a);
        } else if (op == "sound_stopallsounds") {
            addDef(attr("sound_state", actor));
        } else if (op == "looks_nextbackdrop") {
            DefKey a = attr("backdrop", stageActor());
            addDef(a);
            addUse(a);
        } else if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait") {
            addDef(attr("backdrop", stageActor()));
        } else if (op == "motion_movesteps") {
            DefKey x = attr("pos_x", actor);
            DefKey y = attr("pos_y", actor);
            DefKey r = attr("rotation", actor);
            addDef(x);
            addDef(y);
            addUse(x);
            addUse(y);
            addUse(r);
        } else if (op == "motion_turnright" || op == "motion_turnleft") {
            DefKey r = attr("rotation", actor);
            addDef(r);
            addUse(r);
        } else if (op == "motion_gotoxy" || op == "motion_goto") {
            addDef(attr("pos_x", actor));
            addDef(attr("pos_y", actor));
        } else if (op == "motion_glidesecstoxy" || op == "motion_glideto") {
            DefKey x = attr("pos_x", actor);
            DefKey y = attr("pos_y", actor);
            addDef(x);
            addDef(y);
            addUse(x);
            addUse(y);
        } else if (op == "motion_pointindirection") {
            addDef(attr("rotation", actor));
        } else if (op == "motion_pointtowards") {
            DefKey r = attr("rotation", actor);
            addDef(r);
            addUse(attr("pos_x", actor));
            addUse(attr("pos_y", actor));
        } else if (op == "motion_changexby") {
            DefKey x = attr("pos_x", actor);
            addDef(x);
            addUse(x);
        } else if (op == "motion_changeyby") {
            DefKey y = attr("pos_y", actor);
            addDef(y);
            addUse(y);
        } else if (op == "motion_setx") {
            addDef(attr("pos_x", actor));
        } else if (op == "motion_sety") {
            addDef(attr("pos_y", actor));
        } else if (op == "motion_ifonedgebounce") {
            DefKey x = attr("pos_x", actor);
            DefKey y = attr("pos_y", actor);
            DefKey r = attr("rotation", actor);
            addDef(x);
            addDef(y);
            addDef(r);
            addUse(x);
            addUse(y);
            addUse(r);
        } else if (op == "motion_setrotationstyle") {
            addDef(attr("rotation_style", actor));
        } else if (op == "sensing_setdragmode") {
            addDef(attr("drag_mode", actor));
        } else if (op == "sensing_resettimer") {
            addDef(attr("timer", stageActor()));
        } else if (op == "sensing_askandwait") {
            addDef(answerKey());
            addUse(attr("visibility", actor));
        } else if (op == "videoSensing_videoToggle") {
            addDef(attr("video_state", stageActor()));
        } else if (op == "videoSensing_setVideoTransparency") {
            addDef(attr("video_transparency", stageActor()));
        }
        scanAllInputs(b);
    }

    void scanEvent(const Block& b) {
        const std::string& op = b.opcode;
        if (op == "event_whenbackdropswitchesto") {
            addUse(attr("backdrop", stageActor()));
        } else if (op == "videoSensing_whenMotionGreaterThan") {
            addUse(attr("video_state", stageActor()));
            scanAllInputs(b);
        } else if (op == "event_whengreaterthan") {
            std::string attrName = getFieldValue(b, "WHEN_GREATER_THAN_MENU");
            std::transform(attrName.begin(), attrName.end(), attrName.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (attrName == "timer") addUse(attr("timer", stageActor()));
            scanAllInputs(b);
        }
    }
};

enum class CfgNodeKind {
    Entry,
    Exit,
    Event,
    Statement,
    Procedure,
    CallReturn,
    CloneEvent,
    Message
};

struct CfgNode {
    int id = 0;
    CfgNodeKind kind = CfgNodeKind::Statement;
    std::string actor;
    std::string scriptId;
    bool isScript = false;
    bool isCloneScript = false;
    std::string blockId;
    std::string extra;
    std::vector<DefKey> defs;
    std::vector<DefKey> uses;
    std::set<int> succ;
};

class InitializationCfg {
public:
    const Program& program;
    std::vector<CfgNode> nodes;
    int entryId = 0;
    int exitId = 1;

    std::map<std::string, int> cloneNodes;
    std::map<std::string, int> messageNodes;
    std::map<std::string, int> procedureNodes;
    std::map<int, std::vector<int>> procedureEnds;
    struct CallLink {
        int returnNode;
        int procNode;
    };
    std::vector<CallLink> calls;
    std::vector<int> expressionBroadcasts;
    std::vector<int> receivedMessages;

    std::vector<int> current;
    bool currentIsScript = true;
    bool currentIsCloneScript = false;
    std::string currentScriptId;

    explicit InitializationCfg(const Program& p) : program(p) {
        CfgNode e;
        e.kind = CfgNodeKind::Entry;
        e.id = 0;
        nodes.push_back(std::move(e));
        CfgNode x;
        x.kind = CfgNodeKind::Exit;
        x.id = 1;
        nodes.push_back(std::move(x));
    }

    int addNode(CfgNodeKind kind) {
        CfgNode n;
        n.id = static_cast<int>(nodes.size());
        n.kind = kind;
        nodes.push_back(std::move(n));
        return static_cast<int>(nodes.size()) - 1;
    }

    CfgNode& node(int id) { return nodes[static_cast<size_t>(id)]; }
    const CfgNode& node(int id) const { return nodes[static_cast<size_t>(id)]; }

    void addEdge(int from, int to) {
        if (from < 0 || to < 0) return;
        nodes[static_cast<size_t>(from)].succ.insert(to);
    }

    int getCloneNode(const std::string& actorName) {
        auto it = cloneNodes.find(actorName);
        if (it != cloneNodes.end()) return it->second;
        int id = addNode(CfgNodeKind::CloneEvent);
        node(id).extra = actorName;
        cloneNodes[actorName] = id;
        return id;
    }

    int getMessageNode(const std::string& messageName) {
        auto it = messageNodes.find(messageName);
        if (it != messageNodes.end()) return it->second;
        int id = addNode(CfgNodeKind::Message);
        node(id).extra = messageName;
        messageNodes[messageName] = id;
        return id;
    }

    int getProcedureNode(const std::string& actorName, const std::string& procName) {
        std::string key = actorName + "\x1f" + procName;
        auto it = procedureNodes.find(key);
        if (it != procedureNodes.end()) return it->second;
        int id = addNode(CfgNodeKind::Procedure);
        node(id).extra = procName;
        procedureNodes[key] = id;
        return id;
    }

    int addStatement(const Target& target, const Block& b) {
        int id = addNode(CfgNodeKind::Statement);
        CfgNode& n = node(id);
        n.actor = target.name;
        n.scriptId = currentScriptId;
        n.isScript = currentIsScript;
        n.isCloneScript = currentIsCloneScript;
        n.blockId = b.id;
        UsageScanner sc(program, target, target.name, currentScriptId);
        sc.scanStatement(b);
        n.defs = std::move(sc.defs);
        n.uses = std::move(sc.uses);
        for (int pred : current) addEdge(pred, id);
        current = {id};
        return id;
    }

    void addEdgeFromCurrent(int to) {
        for (int pred : current) addEdge(pred, to);
        current = {to};
    }

    void addEdgeToExit() {
        for (int n : current) addEdge(n, exitId);
        current.clear();
    }

    void visitStmtChain(const Target& target, const std::string& firstId) {
        std::unordered_set<std::string> visited;
        std::string id = firstId;
        while (!id.empty() && visited.insert(id).second) {
            const Block* b = target.getBlock(id);
            if (!b || b->shadow) break;
            visitStmt(target, *b);
            id = b->next;
        }
    }

    void visitSubstack(const Target& target, const Block& b, const std::string& key) {
        const Input* in = getInput(b, key);
        if (!in || in->blockId.empty()) return;
        visitStmtChain(target, in->blockId);
    }

    std::optional<std::string> staticBroadcastName(const Target& target, const Block& b) {
        const Input* in = getInput(b, "BROADCAST_INPUT");
        if (!in) return std::nullopt;
        if (in->isLiteral) {
            if (in->literalType == 11 || in->literalType == 10) return in->literalValue;
            return std::nullopt;
        }
        if (!in->blockId.empty()) {
            const Block* mb = target.getBlock(in->blockId);
            if (mb && mb->opcode == "event_broadcast_menu") {
                auto it = mb->fields.find("BROADCAST_OPTION");
                if (it != mb->fields.end()) return it->second.value;
            }
        }
        return std::nullopt;
    }

    void visitStmt(const Target& target, const Block& b) {
        const std::string& op = b.opcode;
        int stmtId = addStatement(target, b);

        if (op == "control_forever") {
            visitSubstack(target, b, "SUBSTACK");
            addEdgeFromCurrent(stmtId);
            addEdgeToExit();
            return;
        }
        if (op == "control_repeat") {
            visitSubstack(target, b, "SUBSTACK");
            addEdgeFromCurrent(stmtId);
            return;
        }
        if (op == "control_repeat_until") {
            visitSubstack(target, b, "SUBSTACK");
            addEdgeFromCurrent(stmtId);
            addEdge(stmtId, exitId);
            return;
        }
        if (op == "control_if") {
            visitSubstack(target, b, "SUBSTACK");
            current.push_back(stmtId);
            return;
        }
        if (op == "control_if_else") {
            visitSubstack(target, b, "SUBSTACK");
            std::vector<int> endOfThen = current;
            current = {stmtId};
            visitSubstack(target, b, "SUBSTACK2");
            for (int n : endOfThen) current.push_back(n);
            return;
        }
        if (op == "control_wait_until") {
            addEdge(stmtId, exitId);
            current = {stmtId};
            return;
        }
        if (op == "control_stop" || op == "control_delete_this_clone") {
            addEdge(stmtId, exitId);
            return;
        }
        if (op == "control_create_clone_of") {
            auto nameOpt = cloneChoiceName(target, b);
            if (nameOpt) {
                int clone = getCloneNode(*nameOpt);
                addEdge(clone, exitId);
                addEdge(stmtId, clone);
            } else {
                for (const auto& actor : program.targets) {
                    if (actor.isStage) continue;
                    int clone = getCloneNode(actor.name);
                    addEdge(clone, exitId);
                    addEdge(stmtId, clone);
                }
            }
            return;
        }
        if (op == "event_broadcast" || op == "event_broadcastandwait") {
            auto msgOpt = staticBroadcastName(target, b);
            if (msgOpt) {
                int msg = getMessageNode(*msgOpt);
                addEdge(msg, exitId);
                addEdge(stmtId, msg);
            } else {
                expressionBroadcasts.push_back(stmtId);
            }
            return;
        }
        if (op == "procedures_call") {
            std::string proccode = b.mutation.proccode;
            std::string fixed;
            for (size_t i = 0; i < proccode.size(); ++i) {
                if (i + 1 < proccode.size() && proccode[i] == '%' && proccode[i + 1] == 'n') {
                    fixed += "%s";
                    ++i;
                } else {
                    fixed.push_back(proccode[i]);
                }
            }
            proccode = fixed;
            int procNode = getProcedureNode(target.name, proccode);
            addEdge(stmtId, procNode);
            int retId = addNode(CfgNodeKind::CallReturn);
            current = {retId};
            calls.push_back({retId, procNode});
            return;
        }
    }

    void buildScripts() {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = target.getBlock(rootId);
                if (!root || root->shadow) continue;
                if (isProcedureRootOpcode(root->opcode)) {
                    buildProcedure(target, *root);
                } else {
                    buildScript(target, *root);
                }
            }
        }
        for (int n : current) addEdge(n, exitId);
        current.clear();
        connectCalls();
        connectBroadcasts();
        if (nodes[static_cast<size_t>(entryId)].succ.empty()) addEdge(entryId, exitId);
    }

private:
    void collectProcedureBodyDefs(const Target& target, const std::string& firstId, CfgNode& procNode) {
        std::function<void(const std::string&)> rec = [&](const std::string& id) {
            if (id.empty()) return;
            const Block* b = target.getBlock(id);
            if (!b || b->shadow) return;
            const std::string& op = b->opcode;
            if (op == "data_setvariableto" || op == "data_changevariableby") {
                UsageScanner sc(program, target, target.name, procNode.scriptId);
                sc.addDef(sc.varField(*b));
                for (const auto& d : sc.defs) {
                    if (std::find(procNode.defs.begin(), procNode.defs.end(), d) == procNode.defs.end()) {
                        procNode.defs.push_back(d);
                    }
                }
            } else if (op == "sensing_askandwait") {
                DefKey a{DefKey::Kind::Answer, "", "answer", ""};
                if (std::find(procNode.defs.begin(), procNode.defs.end(), a) == procNode.defs.end()) {
                    procNode.defs.push_back(a);
                }
            } else if (op == "data_addtolist" || op == "data_deletealloflist" ||
                       op == "data_deleteoflist" || op == "data_insertatlist" ||
                       op == "data_replaceitemoflist") {
                UsageScanner sc(program, target, target.name, procNode.scriptId);
                sc.addDef(sc.listField(*b));
                for (const auto& d : sc.defs) {
                    if (std::find(procNode.defs.begin(), procNode.defs.end(), d) == procNode.defs.end()) {
                        procNode.defs.push_back(d);
                    }
                }
            }
            const Input* s1 = getInput(*b, "SUBSTACK");
            if (s1 && !s1->blockId.empty()) rec(s1->blockId);
            const Input* s2 = getInput(*b, "SUBSTACK2");
            if (s2 && !s2->blockId.empty()) rec(s2->blockId);
            if (!b->next.empty()) rec(b->next);
        };
        rec(firstId);
    }

    void buildProcedure(const Target& target, const Block& root) {
        current.clear();
        const ProcedureInfo* info = target.findProcedureByDefBlock(root.id);
        std::string proccode;
        std::vector<std::string> argNames;
        if (info) {
            proccode = info->proccode;
            argNames = info->argNames;
        }
        if (proccode.empty()) {
            const Block* proto = getInputBlock(target, root, "custom_block");
            if (proto) {
                proccode = proto->mutation.proccode;
                argNames = proto->mutation.argumentNames;
            }
        }
        std::string fixed;
        for (size_t i = 0; i < proccode.size(); ++i) {
            if (i + 1 < proccode.size() && proccode[i] == '%' && proccode[i + 1] == 'n') {
                fixed += "%s";
                ++i;
            } else {
                fixed.push_back(proccode[i]);
            }
        }
        proccode = fixed;

        int procNodeId = getProcedureNode(target.name, proccode);
        CfgNode& procNode = node(procNodeId);
        procNode.scriptId = root.id;
        procNode.isScript = false;
        procNode.isCloneScript = false;
        procNode.blockId = root.id;
        for (const auto& argName : argNames) {
            DefKey d{DefKey::Kind::Param, "", argName, root.id};
            if (std::find(procNode.defs.begin(), procNode.defs.end(), d) == procNode.defs.end()) {
                procNode.defs.push_back(d);
            }
        }
        collectProcedureBodyDefs(target, root.next, procNode);

        current = {procNodeId};
        currentScriptId = root.id;
        currentIsScript = false;
        currentIsCloneScript = false;
        visitStmtChain(target, root.next);
        procedureEnds[procNodeId] = current;
        // Intentionally keep current; LitterBox calls addMissingEdgesToExit after visiting all scripts.
    }

    void buildScript(const Target& target, const Block& root) {
        current.clear();
        currentScriptId = root.id;
        currentIsScript = true;
        currentIsCloneScript = root.opcode == "control_start_as_clone";
        const std::string& op = root.opcode;
        if (!isEventRootOpcode(op)) {
            // Loose script: no event node.
            visitStmtChain(target, root.id);
            addEdgeToExit();
            return;
        }

        if (op == "event_whenbroadcastreceived") {
            std::string msg = getFieldValue(root, "BROADCAST_OPTION");
            int msgNode = getMessageNode(msg);
            addEdge(msgNode, exitId);
            receivedMessages.push_back(msgNode);
            current = {msgNode};
        } else if (op == "control_start_as_clone") {
            int clone = getCloneNode(target.name);
            addEdge(clone, exitId);
            current = {clone};
        } else {
            int evId = addNode(CfgNodeKind::Event);
            CfgNode& ev = node(evId);
            ev.actor = target.name;
            ev.scriptId = root.id;
            ev.isScript = true;
            ev.isCloneScript = false;
            ev.blockId = root.id;
            UsageScanner sc(program, target, target.name, root.id);
            sc.scanEvent(root);
            ev.defs = std::move(sc.defs);
            ev.uses = std::move(sc.uses);

            bool fromEntry = false;
            if (op == "event_whenflagclicked" || op == "event_whenkeypressed" ||
                op == "event_whenthisspriteclicked" || op == "event_whenstageclicked" ||
                op == "videoSensing_whenMotionGreaterThan" || op == "event_whengreaterthan") {
                fromEntry = true;
            }
            addEdge(evId, exitId);
            if (fromEntry) addEdge(entryId, evId);
            current = {evId};
        }

        visitStmtChain(target, root.next);
        addEdgeToExit();
    }

    void connectCalls() {
        for (const auto& call : calls) {
            auto it = procedureEnds.find(call.procNode);
            if (it == procedureEnds.end()) {
                addEdge(call.procNode, call.returnNode);
            } else {
                for (int endNode : it->second) addEdge(endNode, call.returnNode);
            }
        }
    }

    void connectBroadcasts() {
        for (int bNode : expressionBroadcasts) {
            for (int hNode : receivedMessages) {
                addEdge(hNode, exitId);
                addEdge(bNode, hNode);
            }
        }
    }
};

class MissingInitializationFinder final : public IssueFinder {
public:
    std::string name() const override { return "missing_initialization"; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        (void)ignoreLooseBlocks; // LitterBox explicitly ignores this flag for MissingInitialization.
        InitializationCfg cfg(program);
        cfg.buildScripts();

        const size_t nodeCount = cfg.nodes.size();

        // Give every distinct DefKey an integer id in DefKey order so bitsets
        // can replace the string-keyed std::set fixed point.
        std::vector<DefKey> keys;
        for (const auto& n : cfg.nodes) {
            keys.insert(keys.end(), n.defs.begin(), n.defs.end());
            keys.insert(keys.end(), n.uses.begin(), n.uses.end());
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        const int keyCount = static_cast<int>(keys.size());
        if (keyCount == 0) return;

        std::map<DefKey, int> keyIds;
        for (int i = 0; i < keyCount; ++i) keyIds.emplace(keys[static_cast<size_t>(i)], i);

        const int wordCount = (keyCount + 63) / 64;
        const size_t totalWords = nodeCount * static_cast<size_t>(wordCount);

        std::vector<uint64_t> allMask(static_cast<size_t>(wordCount), ~uint64_t{0});
        if (keyCount % 64 != 0) {
            allMask.back() = (uint64_t{1} << (keyCount % 64)) - 1;
        }

        std::vector<uint64_t> defMask(totalWords, 0);
        std::vector<uint64_t> useMask(totalWords, 0);
        for (size_t v = 0; v < nodeCount; ++v) {
            const size_t off = v * static_cast<size_t>(wordCount);
            const CfgNode& n = cfg.nodes[v];
            for (const auto& d : n.defs) {
                int id = keyIds.find(d)->second;
                defMask[off + static_cast<size_t>(id / 64)] |= uint64_t{1} << (id % 64);
            }
            for (const auto& u : n.uses) {
                int id = keyIds.find(u)->second;
                useMask[off + static_cast<size_t>(id / 64)] |= uint64_t{1} << (id % 64);
            }
        }

        const int entry = cfg.entryId;
        std::vector<uint64_t> delta(static_cast<size_t>(wordCount), 0);

        // Forward reachability of use facts per DefKey. reachUse[v] holds keys
        // arriving at v; sentUse[v] holds keys that may leave v (not killed by v).
        std::vector<uint64_t> reachUse(totalWords, 0);
        std::vector<uint64_t> sentUse(totalWords, 0);
        {
            const size_t entryOff = static_cast<size_t>(entry) * static_cast<size_t>(wordCount);
            for (int w = 0; w < wordCount; ++w) reachUse[entryOff + static_cast<size_t>(w)] = allMask[static_cast<size_t>(w)];
            std::vector<uint8_t> inQueue(nodeCount, 0);
            std::vector<int> worklist;
            worklist.push_back(entry);
            inQueue[static_cast<size_t>(entry)] = 1;
            while (!worklist.empty()) {
                int v = worklist.back();
                worklist.pop_back();
                inQueue[static_cast<size_t>(v)] = 0;
                const size_t off = static_cast<size_t>(v) * static_cast<size_t>(wordCount);
                uint64_t* rv = &reachUse[off];
                uint64_t* sv = &sentUse[off];
                const uint64_t* dm = &defMask[off];
                bool any = false;
                for (int w = 0; w < wordCount; ++w) {
                    const size_t wi = static_cast<size_t>(w);
                    uint64_t d = (rv[wi] & ~dm[wi]) & ~sv[wi];
                    delta[wi] = d;
                    if (d) {
                        sv[wi] |= d;
                        any = true;
                    }
                }
                if (!any) continue;
                for (int s : cfg.nodes[static_cast<size_t>(v)].succ) {
                    const size_t soff = static_cast<size_t>(s) * static_cast<size_t>(wordCount);
                    uint64_t* rs = &reachUse[soff];
                    bool added = false;
                    for (int w = 0; w < wordCount; ++w) {
                        const size_t wi = static_cast<size_t>(w);
                        uint64_t bits = delta[wi] & ~rs[wi];
                        if (bits) {
                            rs[wi] |= bits;
                            added = true;
                        }
                    }
                    if (added && !inQueue[static_cast<size_t>(s)]) {
                        inQueue[static_cast<size_t>(s)] = 1;
                        worklist.push_back(s);
                    }
                }
            }
        }

        // Forward reachability of def facts per DefKey, killed by uses.
        std::vector<uint64_t> reachDef(totalWords, 0);
        std::vector<uint64_t> sentDef(totalWords, 0);
        {
            const size_t entryOff = static_cast<size_t>(entry) * static_cast<size_t>(wordCount);
            for (int w = 0; w < wordCount; ++w) reachDef[entryOff + static_cast<size_t>(w)] = allMask[static_cast<size_t>(w)];
            std::vector<uint8_t> inQueue(nodeCount, 0);
            std::vector<int> worklist;
            worklist.push_back(entry);
            inQueue[static_cast<size_t>(entry)] = 1;
            while (!worklist.empty()) {
                int v = worklist.back();
                worklist.pop_back();
                inQueue[static_cast<size_t>(v)] = 0;
                const size_t off = static_cast<size_t>(v) * static_cast<size_t>(wordCount);
                uint64_t* rv = &reachDef[off];
                uint64_t* sv = &sentDef[off];
                const uint64_t* um = &useMask[off];
                bool any = false;
                for (int w = 0; w < wordCount; ++w) {
                    const size_t wi = static_cast<size_t>(w);
                    uint64_t d = (rv[wi] & ~um[wi]) & ~sv[wi];
                    delta[wi] = d;
                    if (d) {
                        sv[wi] |= d;
                        any = true;
                    }
                }
                if (!any) continue;
                for (int s : cfg.nodes[static_cast<size_t>(v)].succ) {
                    const size_t soff = static_cast<size_t>(s) * static_cast<size_t>(wordCount);
                    uint64_t* rs = &reachDef[soff];
                    bool added = false;
                    for (int w = 0; w < wordCount; ++w) {
                        const size_t wi = static_cast<size_t>(w);
                        uint64_t bits = delta[wi] & ~rs[wi];
                        if (bits) {
                            rs[wi] |= bits;
                            added = true;
                        }
                    }
                    if (added && !inQueue[static_cast<size_t>(s)]) {
                        inQueue[static_cast<size_t>(s)] = 1;
                        worklist.push_back(s);
                    }
                }
            }
        }

        // A def fact suppresses the issue when it originates in a script
        // different from the using script. Track per-key script origins.
        std::vector<const std::string*> soleDefScript(static_cast<size_t>(keyCount), nullptr);
        std::vector<uint8_t> multipleDefScripts(static_cast<size_t>(keyCount), 0);
        for (size_t v = 0; v < nodeCount; ++v) {
            const CfgNode& n = cfg.nodes[v];
            if (!n.isScript) continue;
            const size_t off = v * static_cast<size_t>(wordCount);
            for (int w = 0; w < wordCount; ++w) {
                const size_t wi = static_cast<size_t>(w);
                uint64_t bits = sentDef[off + wi] & defMask[off + wi];
                while (bits) {
                    int b = std::countr_zero(bits);
                    bits &= bits - 1;
                    const size_t id = wi * 64 + static_cast<size_t>(b);
                    if (id >= static_cast<size_t>(keyCount)) continue;
                    if (multipleDefScripts[id]) continue;
                    if (!soleDefScript[id]) {
                        soleDefScript[id] = &n.scriptId;
                    } else if (*soleDefScript[id] != n.scriptId) {
                        multipleDefScripts[id] = 1;
                    }
                }
            }
        }

        for (size_t v = 0; v < nodeCount; ++v) {
            const CfgNode& where = cfg.nodes[v];
            const size_t off = v * static_cast<size_t>(wordCount);
            for (int w = 0; w < wordCount; ++w) {
                const size_t wi = static_cast<size_t>(w);
                uint64_t bits = reachUse[off + wi] & useMask[off + wi];
                while (bits) {
                    int b = std::countr_zero(bits);
                    bits &= bits - 1;
                    const size_t id = wi * 64 + static_cast<size_t>(b);
                    if (id >= static_cast<size_t>(keyCount)) continue;
                    const DefKey& d = keys[id];
                    if (d.kind == DefKey::Kind::Var &&
                        (containsCloudPrefix(d.name) || containsCloudPrefix(d.owner))) {
                        continue;
                    }
                    if (d.kind == DefKey::Kind::Attr && d.name == "visibility") continue;

                    bool hasBackup = multipleDefScripts[id] != 0 ||
                                     (soleDefScript[id] != nullptr &&
                                      *soleDefScript[id] != where.scriptId);
                    if (hasBackup) continue;

                    Issue iss;
                    iss.finderName = name();
                    iss.type = IssueType::Bug;
                    iss.severity = IssueSeverity::High;
                    iss.actorName = where.actor;
                    iss.scriptId = where.scriptId;
                    iss.blockId = where.blockId;
                    std::string what;
                    if (d.kind == DefKey::Kind::Var) {
                        what = "Variable \"" + d.name + "\"";
                    } else if (d.kind == DefKey::Kind::List) {
                        what = "List \"" + d.name + "\"";
                    } else if (d.kind == DefKey::Kind::Attr) {
                        what = "Attribute \"" + attrDisplayName(d) + "\"";
                    } else if (d.kind == DefKey::Kind::Param) {
                        what = "Parameter \"" + d.name + "\"";
                    } else {
                        what = "Answer";
                    }
                    if (where.isCloneScript) {
                        iss.hint = what + " is used in a clone script before it has been initialized.";
                    } else {
                        iss.hint = what + " is used before it has been initialized.";
                    }
                    out.push_back(std::move(iss));
                }
            }
        }
    }
};

} // namespace

void registerBugsPart3(FinderList& out) {
    out.push_back(std::make_unique<MissingAskFinder>());
    out.push_back(std::make_unique<MissingBackdropSwitchFinder>());
    out.push_back(std::make_unique<MissingCloneCallFinder>());
    out.push_back(std::make_unique<MissingCloneInitializationFinder>());
    out.push_back(std::make_unique<MissingEraseAllFinder>());
    out.push_back(std::make_unique<MissingInitializationFinder>());
    out.push_back(std::make_unique<MissingLoopMousePositionFinder>());
    out.push_back(std::make_unique<MissingLoopSensingFinder>());
    out.push_back(std::make_unique<MissingPenDownFinder>());
    out.push_back(std::make_unique<MissingPenUpFinder>());
    out.push_back(std::make_unique<MissingResourceFinder>());
    out.push_back(std::make_unique<MissingTerminationConditionFinder>());
}

} // namespace xyo::lint
