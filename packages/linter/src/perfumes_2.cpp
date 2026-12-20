#include "registry.hpp"
#include "xyo_lint/ast.hpp"
#include "xyo_lint/issue.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {

namespace {

constexpr const char* kMatchingParameter = "matching_parameter";
constexpr const char* kMouseFollower = "mouse_follower";
constexpr const char* kMovementInLoop = "movement_in_loop";
constexpr const char* kNestedConditionalChecks = "nested_conditional_checks";
constexpr const char* kNestedLoopsPerfume = "nested_loops_perfume";
constexpr const char* kObjectFollower = "object_follower";
constexpr const char* kParallelisation = "parallelisation";
constexpr const char* kResponsiveLoopSensing = "responsive_loop_sensing";
constexpr const char* kSaySoundSynchronisation = "say_sound_synchronisation";
constexpr const char* kTimer = "timer";
constexpr const char* kUsedVariables = "used_variables";
constexpr const char* kUsedVariablesList = "used_variables_list";
constexpr const char* kUsefulPositionCheck = "useful_position_check";
constexpr const char* kValidTermination = "valid_termination";
constexpr const char* kWaitingCheckStop = "waiting_check_stop";

void addPerfumeIssue(std::vector<Issue>& out,
                     const char* finder,
                     IssueSeverity severity,
                     const Target& target,
                     const std::string& scriptId,
                     const std::string& blockId,
                     const char* hint = nullptr) {
    Issue issue;
    issue.finderName = finder;
    issue.type = IssueType::Perfume;
    issue.severity = severity;
    issue.actorName = target.name;
    issue.scriptId = scriptId;
    issue.blockId = blockId;
    issue.hint = hint ? hint : finder;
    out.push_back(std::move(issue));
}

struct RootInfo {
    const Target* target = nullptr;
    const Block* root = nullptr;
    std::string id;
    std::string bodyStart;
    bool isProcedure = false;
    bool loose = false;
};

bool isTopLevelEvent(const std::string& opcode) {
    return isEventHat(opcode) ||
           opcode == "control_start_as_clone" ||
           opcode == "when_volume_over";
}

bool isLitterIf(const std::string& opcode) {
    return opcode == "control_if" || opcode == "control_if_else";
}

bool isLitterLoop(const std::string& opcode) {
    return opcode == "control_forever" ||
           opcode == "control_repeat" ||
           opcode == "control_repeat_until";
}

bool isArgumentReporter(const std::string& opcode) {
    return opcode == "argument_reporter_string_number" ||
           opcode == "argument_reporter_boolean";
}

template <typename Fn>
void forEachRoot(const Program& program, bool ignoreLooseBlocks, Fn&& fn) {
    for (const auto& target : program.targets) {
        for (const auto& sid : target.scripts) {
            const Block* root = target.getBlock(sid);
            if (!root) continue;
            if (root->shadow) continue;
            if (isShadowOpcode(root->opcode)) continue;
            if (root->opcode == "procedures_prototype") continue;

            if (root->opcode == "procedures_definition") {
                fn(RootInfo{&target, root, sid, root->next, true, false});
            } else if (isTopLevelEvent(root->opcode)) {
                fn(RootInfo{&target, root, sid, root->next, false, false});
            } else {
                if (ignoreLooseBlocks) continue;
                fn(RootInfo{&target, root, sid, root->id, false, true});
            }
        }
    }
}

std::vector<const Block*> directStatements(const Target& target, const std::string& startId) {
    std::vector<const Block*> result;
    if (startId.empty()) return result;
    std::unordered_set<std::string> seen;
    const Block* b = target.getBlock(startId);
    while (b && seen.insert(b->id).second) {
        if (b->opcode == "procedures_definition" || b->opcode == "procedures_prototype") break;
        if (b->opcode.find("_menu") != std::string::npos) break;
        if (b->shadow && isArgumentReporter(b->opcode)) break;
        result.push_back(b);
        if (b->next.empty()) break;
        b = target.getBlock(b->next);
    }
    return result;
}

std::string substackStartId(const Block& block, const std::string& inputName) {
    const Input* in = getInput(block, inputName);
    if (!in || in->blockId.empty()) return {};
    return in->blockId;
}

std::vector<const Block*> substackStatements(const Target& target,
                                             const Block& block,
                                             const std::string& inputName) {
    return directStatements(target, substackStartId(block, inputName));
}

bool conditionSpecified(const Target& target, const Block& block) {
    (void)target;
    const Input* in = getInput(block, "CONDITION");
    if (!in) return false;
    if (!in->blockId.empty()) return true;
    if (in->isLiteral) return true;
    return false;
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

template <typename Fn>
void walkExpressionBlocks(const Target& target, const Block& block, Fn&& fn) {
    fn(block);
    for (const auto& kv : block.inputs) {
        if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
        if (kv.second.blockId.empty()) continue;
        const Block* child = target.getBlock(kv.second.blockId);
        if (child) walkExpressionBlocks(target, *child, fn);
    }
}

enum class PositionKind {
    None,
    Mouse,
    Random,
    FromExpression
};

PositionKind classifyPosition(const Target& target,
                              const Block& block,
                              const std::string& inputName,
                              const std::string& fieldName) {
    const Input* in = getInput(block, inputName);
    if (!in) return PositionKind::None;
    if (!in->blockId.empty()) {
        const Block* menu = target.getBlock(in->blockId);
        if (menu && in->shadowType == 1) {
            auto fit = menu->fields.find(fieldName);
            if (fit != menu->fields.end()) {
                const std::string& value = fit->second.value;
                if (value == "_mouse_") return PositionKind::Mouse;
                if (value == "_random_") return PositionKind::Random;
                return PositionKind::FromExpression;
            }
        }
        return PositionKind::FromExpression;
    }
    if (in->isLiteral) return PositionKind::FromExpression;
    return PositionKind::FromExpression;
}

std::vector<std::string> procedureArgNames(const Target& target, const Block& def) {
    const ProcedureInfo* info = target.findProcedureByDefBlock(def.id);
    if (info && !info->argNames.empty()) return info->argNames;
    const Block* proto = getInputBlock(target, def, "custom_block");
    if (proto && !proto->mutation.argumentNames.empty()) return proto->mutation.argumentNames;
    if (info) return info->argNames;
    return {};
}

struct VarKey {
    std::string owner;
    std::string name;

    bool operator==(const VarKey& other) const {
        return owner == other.owner && name == other.name;
    }
    bool operator<(const VarKey& other) const {
        if (owner != other.owner) return owner < other.owner;
        return name < other.name;
    }
};

struct BindingResolver {
    const Program& program;
    const Target& current;
    bool isList;

    std::optional<VarKey> exactIn(const Target& target,
                                  const std::string& name,
                                  const std::string& id) const {
        if (id.empty()) return std::nullopt;
        if (isList) {
            auto it = target.lists.find(id);
            if (it != target.lists.end() && it->second.name == name) {
                return VarKey{target.name, it->second.name};
            }
        } else {
            auto it = target.variables.find(id);
            if (it != target.variables.end() && it->second.name == name) {
                return VarKey{target.name, it->second.name};
            }
        }
        return std::nullopt;
    }

    std::optional<VarKey> byNameIn(const Target& target, const std::string& name) const {
        if (isList) {
            for (const auto& kv : target.lists) {
                if (kv.second.name == name) return VarKey{target.name, kv.second.name};
            }
        } else {
            for (const auto& kv : target.variables) {
                if (kv.second.name == name) return VarKey{target.name, kv.second.name};
            }
        }
        return std::nullopt;
    }

    std::optional<VarKey> byIdAnywhere(const std::string& id) const {
        if (id.empty()) return std::nullopt;
        for (const auto& target : program.targets) {
            if (isList) {
                auto it = target.lists.find(id);
                if (it != target.lists.end()) return VarKey{target.name, it->second.name};
            } else {
                auto it = target.variables.find(id);
                if (it != target.variables.end()) return VarKey{target.name, it->second.name};
            }
        }
        return std::nullopt;
    }

    VarKey resolve(const std::string& name, const std::string& id) const {
        if (auto key = exactIn(current, name, id)) return *key;
        if (const Target* stage = program.stage()) {
            if (auto key = exactIn(*stage, name, id)) return *key;
        }
        if (auto key = byNameIn(current, name)) return *key;
        if (const Target* stage = program.stage()) {
            if (auto key = byNameIn(*stage, name)) return *key;
        }
        if (auto key = byIdAnywhere(id)) return *key;
        return VarKey{"Stage", name};
    }
};

VarKey resolveFieldBinding(const Program& program,
                           const Target& target,
                           const Block& block,
                           const std::string& fieldName,
                           bool isList) {
    BindingResolver resolver{program, target, isList};
    return resolver.resolve(getFieldValue(block, fieldName), getFieldId(block, fieldName));
}

std::string numberKey(double value) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", value);
    return std::string(buf);
}

bool parseNumberFull(const std::string& text, double& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    double value = std::strtod(text.c_str(), &end);
    if (!end || end == text.c_str() || *end != '\0') return false;
    if (!std::isfinite(value)) return false;
    out = value;
    return true;
}

std::string expressionKey(const Target& target, const Input& input, int depth);

std::string expressionBlockKey(const Target& target, const Block& block, int depth) {
    if (depth > 32) return block.opcode;
    std::string out = block.opcode;
    out += "{f:";
    for (const auto& kv : block.fields) {
        out += kv.first;
        out += '=';
        out += kv.second.value;
        out += ';';
    }
    out += "i:";
    for (const auto& kv : block.inputs) {
        if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
        out += kv.first;
        out += '=';
        out += expressionKey(target, kv.second, depth + 1);
        out += ';';
    }
    out += '}';
    return out;
}

std::string expressionKey(const Target& target, const Input& input, int depth) {
    if (input.isLiteral) {
        if (input.literalType == 12) return std::string("v:") + input.literalValue;
        if (input.literalType == 13) return std::string("l:") + input.literalValue;
        double num = 0.0;
        if (parseNumberFull(input.literalValue, num)) return std::string("n:") + numberKey(num);
        return std::string("s:") + input.literalValue;
    }
    if (!input.blockId.empty()) {
        const Block* block = target.getBlock(input.blockId);
        if (block) return expressionBlockKey(target, *block, depth + 1);
    }
    return std::string();
}

bool isEmptyStringLiteralInput(const Block& block, const std::string& inputName) {
    const Input* in = getInput(block, inputName);
    if (!in || !in->isLiteral) return false;
    if (in->literalType == 12 || in->literalType == 13) return false;
    return in->literalValue.empty();
}

// ---------------------------------------------------------------------------
// matching_parameter
// ---------------------------------------------------------------------------

class MatchingParameterFinder final : public IssueFinder {
public:
    std::string name() const override { return kMatchingParameter; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        (void)ignoreLooseBlocks;
        for (const auto& target : program.targets) {
            for (const Block* def : [&] {
                     std::vector<const Block*> defs;
                     for (const auto& sid : target.scripts) {
                         const Block* b = target.getBlock(sid);
                         if (b && b->opcode == "procedures_definition") defs.push_back(b);
                     }
                     return defs;
                 }()) {
                std::vector<std::string> params = procedureArgNames(target, *def);
                std::unordered_set<std::string> checked;
                std::unordered_set<std::string> visited;

                std::function<void(const std::string&)> rec = [&](const std::string& id) {
                    if (id.empty() || !visited.insert(id).second) return;
                    const Block* b = target.getBlock(id);
                    if (!b) return;
                    if (isArgumentReporter(b->opcode)) {
                        std::string paramName = getFieldValue(*b, "VALUE");
                        if (checked.insert(paramName).second) {
                            if (std::find(params.begin(), params.end(), paramName) != params.end()) {
                                addPerfumeIssue(out, kMatchingParameter, IssueSeverity::Low,
                                                target, def->id, b->id);
                            }
                        }
                    }
                    for (const auto& kv : b->inputs) {
                        if (!kv.second.blockId.empty()) rec(kv.second.blockId);
                    }
                    if (!b->next.empty()) rec(b->next);
                };
                rec(def->next);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// mouse_follower / object_follower
// ---------------------------------------------------------------------------

struct FollowerState {
    bool insideLoop = false;
    bool pointToTarget = false;
};

template <bool IsMouse>
class FollowerFinderBase : public IssueFinder {
public:
    std::string name() const override {
        return IsMouse ? kMouseFollower : kObjectFollower;
    }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        FollowerState state;
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            walkList(*root.target, root.bodyStart, root, state, out);
        });
    }

private:
    static bool matches(PositionKind kind) {
        return IsMouse ? (kind == PositionKind::Mouse) : (kind == PositionKind::FromExpression);
    }

    static void iterateLoopBody(const Target& target,
                                const Block& loop,
                                const RootInfo& root,
                                FollowerState& state,
                                std::vector<Issue>& out) {
        const char* finder = IsMouse ? kMouseFollower : kObjectFollower;
        state.insideLoop = true;
        const std::vector<const Block*> stmts = substackStatements(target, loop, "SUBSTACK");
        for (const Block* stmt : stmts) {
            const std::string& op = stmt->opcode;
            if (op == "motion_goto" || op == "motion_movesteps") {
                if (op == "motion_goto") {
                    if (state.insideLoop &&
                        matches(classifyPosition(target, *stmt, "TO", "TO"))) {
                        addPerfumeIssue(out, finder, IssueSeverity::Medium,
                                        target, root.id, stmt->id);
                    }
                } else {
                    if (state.insideLoop && state.pointToTarget) {
                        addPerfumeIssue(out, finder, IssueSeverity::Medium,
                                        target, root.id, stmt->id);
                        state.pointToTarget = false;
                    }
                }
                state.pointToTarget = false;
            } else if (op == "motion_pointtowards") {
                if (state.insideLoop &&
                    matches(classifyPosition(target, *stmt, "TOWARDS", "TOWARDS"))) {
                    state.pointToTarget = true;
                }
            } else {
                state.pointToTarget = false;
            }
        }
        state.insideLoop = false;
    }

    static void walkList(const Target& target,
                         const std::string& startId,
                         const RootInfo& root,
                         FollowerState& state,
                         std::vector<Issue>& out) {
        const std::vector<const Block*> stmts = directStatements(target, startId);
        for (const Block* stmt : stmts) {
            if (isLitterLoop(stmt->opcode)) {
                iterateLoopBody(target, *stmt, root, state, out);
            } else {
                for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                    std::string subStart = substackStartId(*stmt, sub);
                    if (!subStart.empty()) {
                        walkList(target, subStart, root, state, out);
                    }
                }
            }
        }
    }
};

using MouseFollowerFinder = FollowerFinderBase<true>;
using ObjectFollowerFinder = FollowerFinderBase<false>;

// ---------------------------------------------------------------------------
// movement_in_loop
// ---------------------------------------------------------------------------

class MovementInLoopFinder final : public IssueFinder {
public:
    std::string name() const override { return kMovementInLoop; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        bool hasKeyPressed = false;
        bool insideLoop = false;
        bool inCondition = false;
        bool subsequentMovement = false;

        auto isMovement = [](const std::string& op) {
            return op == "motion_movesteps" ||
                   op == "motion_changexby" ||
                   op == "motion_changeyby" ||
                   op == "motion_pointindirection" ||
                   op == "motion_turnright" ||
                   op == "motion_turnleft";
        };

        auto visitConditionExpr = [&](const RootInfo& root, const Block& expr) {
            std::function<void(const Block&)> rec = [&](const Block& b) {
                if (b.opcode == "sensing_keypressed") {
                    if (insideLoop && inCondition) hasKeyPressed = true;
                    return;
                }
                for (const auto& iv : b.inputs) {
                    if (iv.first == "SUBSTACK" || iv.first == "SUBSTACK2") continue;
                    if (iv.second.blockId.empty()) continue;
                    const Block* c = root.target->getBlock(iv.second.blockId);
                    if (c) rec(*c);
                }
            };
            rec(expr);
        };

        std::function<void(const RootInfo&, const std::string&)> walkListImpl =
            [&](const RootInfo& root, const std::string& startId) {
                const std::vector<const Block*> stmts = directStatements(*root.target, startId);
                for (const Block* stmt : stmts) {
                    const std::string& op = stmt->opcode;
                    if (op == "control_forever") {
                        insideLoop = true;
                        walkListImpl(root, substackStartId(*stmt, "SUBSTACK"));
                        insideLoop = false;
                        continue;
                    }
                    if (op == "control_if" || op == "control_if_else") {
                        if (insideLoop) {
                            inCondition = true;
                            const Block* cond = getInputBlock(*root.target, *stmt, "CONDITION");
                            if (cond) visitConditionExpr(root, *cond);
                            inCondition = false;
                        }
                        walkListImpl(root, substackStartId(*stmt, "SUBSTACK"));
                        if (op == "control_if_else") {
                            walkListImpl(root, substackStartId(*stmt, "SUBSTACK2"));
                        }
                        continue;
                    }
                    if (isMovement(op)) {
                        if (hasKeyPressed && !subsequentMovement) {
                            addPerfumeIssue(out, kMovementInLoop, IssueSeverity::Medium,
                                            *root.target, root.id, stmt->id);
                            subsequentMovement = true;
                        }
                        continue;
                    }
                    if (op == "sensing_keypressed") {
                        if (insideLoop && inCondition) hasKeyPressed = true;
                        continue;
                    }
                    // Default visitor: traverse substacks and expression inputs.
                    for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                        std::string subStart = substackStartId(*stmt, sub);
                        if (!subStart.empty()) walkListImpl(root, subStart);
                    }
                    for (const auto& kv : stmt->inputs) {
                        if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
                        if (kv.second.blockId.empty()) continue;
                        const Block* child = root.target->getBlock(kv.second.blockId);
                        if (!child) continue;
                        std::function<void(const Block&)> rec = [&](const Block& b) {
                            if (b.opcode == "sensing_keypressed") {
                                if (insideLoop && inCondition) hasKeyPressed = true;
                                return;
                            }
                            for (const auto& iv : b.inputs) {
                                if (iv.first == "SUBSTACK" || iv.first == "SUBSTACK2") continue;
                                if (iv.second.blockId.empty()) continue;
                                const Block* c = root.target->getBlock(iv.second.blockId);
                                if (c) rec(*c);
                            }
                        };
                        rec(*child);
                    }
                }
            };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            if (!root.isProcedure) {
                hasKeyPressed = false;
                insideLoop = false;
                inCondition = false;
                subsequentMovement = false;
            }
            walkListImpl(root, root.bodyStart);
        });
    }
};

// ---------------------------------------------------------------------------
// nested_conditional_checks
// ---------------------------------------------------------------------------

class NestedConditionalChecksFinder final : public IssueFinder {
public:
    std::string name() const override { return kNestedConditionalChecks; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            walkList(*root.target, root.bodyStart, false, root, out);
        });
    }

private:
    static bool hasNestedIf(const Target& target, const Block& block, const std::string& inputName) {
        for (const Block* s : substackStatements(target, block, inputName)) {
            if (isLitterIf(s->opcode)) return true;
        }
        return false;
    }

    static void walkList(const Target& target,
                         const std::string& startId,
                         bool parentOwnerFlagged,
                         const RootInfo& root,
                         std::vector<Issue>& out) {
        const std::vector<const Block*> stmts = directStatements(target, startId);
        for (const Block* stmt : stmts) {
            const std::string& op = stmt->opcode;
            if (isLitterIf(op)) {
                bool hasNested = hasNestedIf(target, *stmt, "SUBSTACK");
                if (op == "control_if_else" && !hasNested) {
                    hasNested = hasNestedIf(target, *stmt, "SUBSTACK2");
                }
                bool flagged = false;
                if (hasNested && !parentOwnerFlagged) {
                    addPerfumeIssue(out, kNestedConditionalChecks, IssueSeverity::Medium,
                                    target, root.id, stmt->id);
                    flagged = true;
                }
                walkList(target, substackStartId(*stmt, "SUBSTACK"), flagged, root, out);
                if (op == "control_if_else") {
                    walkList(target, substackStartId(*stmt, "SUBSTACK2"), flagged, root, out);
                }
            } else if (isLitterLoop(op)) {
                walkList(target, substackStartId(*stmt, "SUBSTACK"), false, root, out);
            } else {
                for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                    std::string subStart = substackStartId(*stmt, sub);
                    if (!subStart.empty()) walkList(target, subStart, false, root, out);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// nested_loops_perfume
// ---------------------------------------------------------------------------

class NestedLoopsPerfumeFinder final : public IssueFinder {
public:
    std::string name() const override { return kNestedLoopsPerfume; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            walkList(*root.target, root.bodyStart, false, root, out);
        });
    }

private:
    static bool loopHasNested(const Target& target, const Block& loop) {
        const std::vector<const Block*> body = substackStatements(target, loop, "SUBSTACK");
        if (body.size() <= 1) return false;
        for (const Block* s : body) {
            if (isLitterLoop(s->opcode)) return true;
        }
        return false;
    }

    static void walkList(const Target& target,
                         const std::string& startId,
                         bool parentOwnerFlagged,
                         const RootInfo& root,
                         std::vector<Issue>& out) {
        const std::vector<const Block*> stmts = directStatements(target, startId);
        for (const Block* stmt : stmts) {
            const std::string& op = stmt->opcode;
            if (isLitterLoop(op)) {
                bool hasNested = loopHasNested(target, *stmt);
                bool flagged = false;
                if (hasNested && !parentOwnerFlagged) {
                    addPerfumeIssue(out, kNestedLoopsPerfume, IssueSeverity::Medium,
                                    target, root.id, stmt->id);
                    flagged = true;
                }
                walkList(target, substackStartId(*stmt, "SUBSTACK"), flagged, root, out);
            } else if (isLitterIf(op)) {
                walkList(target, substackStartId(*stmt, "SUBSTACK"), false, root, out);
                if (op == "control_if_else") {
                    walkList(target, substackStartId(*stmt, "SUBSTACK2"), false, root, out);
                }
            } else {
                for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                    std::string subStart = substackStartId(*stmt, sub);
                    if (!subStart.empty()) walkList(target, subStart, false, root, out);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// parallelisation
// ---------------------------------------------------------------------------

class ParallelisationFinder final : public IssueFinder {
public:
    std::string name() const override { return kParallelisation; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        (void)ignoreLooseBlocks;
        std::vector<std::string> events;

        for (const auto& target : program.targets) {
            for (const auto& sid : target.scripts) {
                const Block* root = target.getBlock(sid);
                if (!root || root->shadow) continue;
                std::string key = eventKey(target, *root);
                if (key.empty()) continue;
                bool duplicate = false;
                for (const auto& existing : events) {
                    if (existing == key) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) {
                    addPerfumeIssue(out, kParallelisation, IssueSeverity::High,
                                    target, root->id, root->id);
                }
                events.push_back(std::move(key));
            }
        }
    }

private:
    static std::string keyCodeFor(const std::string& keyValue) {
        if (keyValue == "any") return "0";
        if (keyValue == "space") return "32";
        if (keyValue == "left arrow") return "37";
        if (keyValue == "up arrow") return "38";
        if (keyValue == "right arrow") return "39";
        if (keyValue == "down arrow") return "40";
        if (keyValue.empty()) return "0";
        if (keyValue.size() >= 1) {
            unsigned char c = static_cast<unsigned char>(keyValue[0]);
            return std::to_string(static_cast<int>(c));
        }
        return "0";
    }

    static std::string eventKey(const Target& target, const Block& root) {
        const std::string& op = root.opcode;
        if (op == "event_whenflagclicked") return "flag";
        if (op == "event_whenkeypressed") {
            return "key:" + keyCodeFor(getFieldValue(root, "KEY_OPTION"));
        }
        if (op == "event_whenbroadcastreceived") {
            return "message:" + getFieldValue(root, "BROADCAST_OPTION");
        }
        if (op == "event_whenthisspriteclicked") return "sprite_clicked";
        if (op == "event_whenstageclicked") return "stage_clicked";
        if (op == "event_whenbackdropswitchesto") {
            std::string backdrop = root.fields.count("BACKDROP")
                                       ? getFieldValue(root, "BACKDROP")
                                       : getFieldValue(root, "BACKDROP_OPTION");
            return "backdrop:" + backdrop;
        }
        if (op == "event_whengreaterthan" || op == "when_volume_over") {
            std::string attr;
            if (op == "when_volume_over") {
                attr = lowerAscii(getFieldValue(root, "MENU_LIST"));
            } else {
                attr = lowerAscii(getFieldValue(root, "WHENGREATERTHANMENU"));
            }
            if (attr == "on_sound_over") attr = "loudness";
            if (attr == "on_time_out") attr = "timer";
            const char* inputName = (op == "when_volume_over") ? "SOUNDVOLUME" : "VALUE";
            const Input* value = getInput(root, inputName);
            std::string valueKey;
            if (value) valueKey = expressionKey(target, *value, 0);
            return "attribute:" + attr + ":" + valueKey;
        }
        return {};
    }
};

// ---------------------------------------------------------------------------
// responsive_loop_sensing
// ---------------------------------------------------------------------------

class ResponsiveLoopSensingFinder final : public IssueFinder {
public:
    std::string name() const override { return kResponsiveLoopSensing; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        bool inCondition = false;
        bool insideEquals = false;
        bool sensingInput = false;
        bool hasTimeConsumingBlock = false;
        bool hasInstantBlock = false;
        bool checkingLoopBody = false;

        auto isTimeConsuming = [](const std::string& op) {
            return op == "motion_glideto" ||
                   op == "motion_glidesecstoxy" ||
                   op == "control_wait" ||
                   op == "looks_thinkforsecs" ||
                   op == "looks_sayforsecs" ||
                   op == "sound_playuntildone";
        };
        auto isInstant = [](const std::string& op) {
            return op == "event_broadcast" ||
                   op == "looks_say" ||
                   op == "looks_think" ||
                   op == "motion_movesteps" ||
                   op == "motion_goto" ||
                   op == "motion_gotoxy" ||
                   op == "motion_pointindirection" ||
                   op == "motion_pointtowards" ||
                   op == "motion_turnleft" ||
                   op == "motion_turnright" ||
                   op == "sound_play" ||
                   op == "data_setvariableto" ||
                   op == "data_changevariableby" ||
                   op == "data_addtolist" ||
                   op == "data_deleteoflist" ||
                   op == "data_deletealloflist" ||
                   op == "data_insertatlist" ||
                   op == "data_replaceitemoflist";
        };
        auto isSensingBool = [](const std::string& op) {
            return op == "sensing_keypressed" ||
                   op == "sensing_touchingobject" ||
                   op == "sensing_mousedown" ||
                   op == "sensing_coloristouchingcolor" ||
                   op == "sensing_touchingcolor" ||
                   op == "sensing_distanceto";
        };

        std::function<void(const RootInfo&, const Block&)> visitExpr;
        std::function<void(const RootInfo&, const std::string&)> walkList;

        auto visitExprInputs = [&](const RootInfo& root, const Block& block) {
            for (const auto& kv : block.inputs) {
                if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
                const Input& in = kv.second;
                if (in.isLiteral) {
                    if (insideEquals && in.literalType == 12) sensingInput = true;
                } else if (!in.blockId.empty()) {
                    const Block* child = root.target->getBlock(in.blockId);
                    if (child) visitExpr(root, *child);
                }
            }
        };

        visitExpr = [&](const RootInfo& root, const Block& block) {
            const std::string& op = block.opcode;
            if (isSensingBool(op)) {
                if (inCondition) sensingInput = true;
                return;
            }
            if (op == "operator_equals") {
                if (inCondition) {
                    insideEquals = true;
                    visitExprInputs(root, block);
                    insideEquals = false;
                }
                return;
            }
            if (op == "data_itemoflist") {
                if (insideEquals) sensingInput = true;
                return;
            }
            if (op == "data_variable") {
                if (insideEquals) sensingInput = true;
                return;
            }
            visitExprInputs(root, block);
        };

        std::function<void(const RootInfo&, const Block&)> visitForever;
        std::function<void(const RootInfo&, const Block&)> visitStmt;

        walkList = [&](const RootInfo& root, const std::string& startId) {
            for (const Block* stmt : directStatements(*root.target, startId)) {
                visitStmt(root, *stmt);
            }
        };

        visitForever = [&](const RootInfo& root, const Block& loop) {
            sensingInput = false;
            hasTimeConsumingBlock = false;
            hasInstantBlock = false;
            checkingLoopBody = true;
            walkList(root, substackStartId(loop, "SUBSTACK"));
            checkingLoopBody = false;
            if (sensingInput && !hasTimeConsumingBlock && hasInstantBlock) {
                addPerfumeIssue(out, kResponsiveLoopSensing, IssueSeverity::Low,
                                *root.target, root.id, loop.id);
            }
        };

        visitStmt = [&](const RootInfo& root, const Block& stmt) {
            const std::string& op = stmt.opcode;
            if (op == "control_forever") {
                visitForever(root, stmt);
                return;
            }
            if (op == "control_if" || op == "control_if_else") {
                if (checkingLoopBody) {
                    inCondition = true;
                    const Block* cond = getInputBlock(*root.target, stmt, "CONDITION");
                    if (cond) visitExpr(root, *cond);
                    inCondition = false;
                    walkList(root, substackStartId(stmt, "SUBSTACK"));
                    if (op == "control_if_else") {
                        walkList(root, substackStartId(stmt, "SUBSTACK2"));
                    }
                }
                return;
            }
            if (op == "control_repeat" || op == "control_repeat_until" || op == "control_while") {
                walkList(root, substackStartId(stmt, "SUBSTACK"));
                return;
            }
            if (checkingLoopBody) {
                if (isTimeConsuming(op)) hasTimeConsumingBlock = true;
                if (isInstant(op)) hasInstantBlock = true;
            }
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                std::string subStart = substackStartId(stmt, sub);
                if (!subStart.empty()) walkList(root, subStart);
            }
        };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            walkList(root, root.bodyStart);
        });
    }
};

// ---------------------------------------------------------------------------
// say_sound_synchronisation
// ---------------------------------------------------------------------------

class SaySoundSynchronisationFinder final : public IssueFinder {
public:
    std::string name() const override { return kSaySoundSynchronisation; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        bool saySomething = false;
        bool afterSound = false;

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            const std::vector<const Block*> stmts = directStatements(*root.target, root.bodyStart);
            for (const Block* stmt : stmts) {
                if (stmt->opcode == "looks_say") {
                    if (saySomething && afterSound) {
                        if (isEmptyStringLiteralInput(*stmt, "MESSAGE")) {
                            addPerfumeIssue(out, kSaySoundSynchronisation, IssueSeverity::High,
                                            *root.target, root.id, stmt->id);
                        }
                        saySomething = false;
                        afterSound = false;
                    } else {
                        saySomething = true;
                    }
                } else if (stmt->opcode == "sound_playuntildone") {
                    if (saySomething) afterSound = true;
                } else {
                    afterSound = false;
                    saySomething = false;
                }
            }
        });
    }
};

// ---------------------------------------------------------------------------
// timer
// ---------------------------------------------------------------------------

class TimerFinder final : public IssueFinder {
public:
    std::string name() const override { return kTimer; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<VarKey> setVariables;

        // Pass 1: collect variables assigned with set-variable-to.
        std::function<void(const RootInfo&, const std::string&)> pass1List;
        std::function<void(const RootInfo&, const Block&)> pass1Stmt;

        pass1List = [&](const RootInfo& root, const std::string& startId) {
            for (const Block* stmt : directStatements(*root.target, startId)) {
                pass1Stmt(root, *stmt);
            }
        };
        pass1Stmt = [&](const RootInfo& root, const Block& stmt) {
            const std::string& op = stmt.opcode;
            if (isLitterLoop(op)) return;
            if (op == "data_setvariableto") {
                setVariables.push_back(resolveFieldBinding(program, *root.target, stmt, "VARIABLE", false));
                return;
            }
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                std::string subStart = substackStartId(stmt, sub);
                if (!subStart.empty()) pass1List(root, subStart);
            }
        };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            pass1List(root, root.bodyStart);
        });

        if (setVariables.empty()) return;

        // Pass 2: find change-variable-by in loops that also contain wait.
        std::function<void(const RootInfo&, const std::string&, bool)> pass2List;
        std::function<void(const RootInfo&, const Block&)> pass2Stmt;

        pass2List = [&](const RootInfo& root, const std::string& startId, bool insideLoop) {
            if (insideLoop) {
                const std::vector<const Block*> stmts = directStatements(*root.target, startId);
                bool waitSec = false;
                for (const Block* stmt : stmts) {
                    if (stmt->opcode == "control_wait") {
                        waitSec = true;
                        break;
                    }
                }
                for (const Block* stmt : stmts) {
                    if (!waitSec || stmt->opcode != "data_changevariableby") continue;
                    VarKey changed = resolveFieldBinding(program, *root.target, *stmt, "VARIABLE", false);
                    for (const auto& qualified : setVariables) {
                        if (changed == qualified) {
                            addPerfumeIssue(out, kTimer, IssueSeverity::High,
                                            *root.target, root.id, stmt->id);
                            break;
                        }
                    }
                }
                return;
            }
            for (const Block* stmt : directStatements(*root.target, startId)) {
                pass2Stmt(root, *stmt);
            }
        };

        pass2Stmt = [&](const RootInfo& root, const Block& stmt) {
            const std::string& op = stmt.opcode;
            if (isLitterLoop(op)) {
                pass2List(root, substackStartId(stmt, "SUBSTACK"), true);
                return;
            }
            if (op == "data_setvariableto") return;
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                std::string subStart = substackStartId(stmt, sub);
                if (!subStart.empty()) pass2List(root, subStart, false);
            }
        };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            pass2List(root, root.bodyStart, false);
        });
    }
};

// ---------------------------------------------------------------------------
// used_variables
// ---------------------------------------------------------------------------

class UsedVariablesFinder final : public IssueFinder {
public:
    std::string name() const override { return kUsedVariables; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<VarKey> flaggedVariables;
        std::set<VarKey> flaggedLists;
        const RootInfo* currentRoot = nullptr;

        auto flagVariable = [&](const VarKey& key, const std::string& blockId) {
            if (!currentRoot) return;
            if (flaggedVariables.insert(key).second) {
                addPerfumeIssue(out, kUsedVariables, IssueSeverity::High,
                                *currentRoot->target, currentRoot->id, blockId,
                                kUsedVariables);
            }
        };
        auto flagList = [&](const VarKey& key, const std::string& blockId) {
            if (!currentRoot) return;
            if (flaggedLists.insert(key).second) {
                addPerfumeIssue(out, kUsedVariables, IssueSeverity::High,
                                *currentRoot->target, currentRoot->id, blockId,
                                kUsedVariablesList);
            }
        };

        auto flagVariableField = [&](const Block& block, const std::string& fieldName,
                                     const std::string& issueBlockId) {
            VarKey key = resolveFieldBinding(program, *currentRoot->target, block, fieldName, false);
            flagVariable(key, issueBlockId);
        };
        auto flagListField = [&](const Block& block, const std::string& fieldName,
                                 const std::string& issueBlockId) {
            VarKey key = resolveFieldBinding(program, *currentRoot->target, block, fieldName, true);
            flagList(key, issueBlockId);
        };

        std::function<void(const Block&)> visitExprBlock;
        std::function<void(const Block&, const std::string&)> processInput;

        processInput = [&](const Block& owner, const std::string& inputName) {
            const Input* in = getInput(owner, inputName);
            if (!in) return;
            if (in->isLiteral) {
                if (in->literalType == 12) {
                    BindingResolver resolver{program, *currentRoot->target, false};
                    flagVariable(resolver.resolve(in->literalValue, in->literalId), owner.id);
                } else if (in->literalType == 13) {
                    BindingResolver resolver{program, *currentRoot->target, true};
                    flagList(resolver.resolve(in->literalValue, in->literalId), owner.id);
                }
            } else if (!in->blockId.empty()) {
                const Block* child = currentRoot->target->getBlock(in->blockId);
                if (child) visitExprBlock(*child);
            }
        };

        visitExprBlock = [&](const Block& block) {
            const std::string& op = block.opcode;
            if (op == "data_itemoflist") {
                processInput(block, "INDEX");
                flagListField(block, "LIST", block.id);
                return;
            }
            if (op == "data_itemnumoflist") {
                processInput(block, "ITEM");
                flagListField(block, "LIST", block.id);
                return;
            }
            if (op == "data_lengthoflist") {
                flagListField(block, "LIST", block.id);
                return;
            }
            if (op == "data_listcontainsitem") {
                flagListField(block, "LIST", block.id);
                processInput(block, "ITEM");
                return;
            }
            if (op == "data_variable") {
                flagVariableField(block, "VARIABLE", block.id);
                return;
            }
            if (op == "data_listcontents") {
                flagListField(block, "LIST", block.id);
                return;
            }
            for (const auto& kv : block.inputs) {
                if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
                processInput(block, kv.first);
            }
        };

        std::function<void(const std::string&)> walkList;
        std::function<void(const Block&)> visitStmt;

        walkList = [&](const std::string& startId) {
            for (const Block* stmt : directStatements(*currentRoot->target, startId)) {
                visitStmt(*stmt);
            }
        };

        visitStmt = [&](const Block& stmt) {
            const std::string& op = stmt.opcode;
            if (op == "control_if") {
                processInput(stmt, "CONDITION");
                walkList(substackStartId(stmt, "SUBSTACK"));
                return;
            }
            if (op == "control_if_else") {
                processInput(stmt, "CONDITION");
                walkList(substackStartId(stmt, "SUBSTACK"));
                walkList(substackStartId(stmt, "SUBSTACK2"));
                return;
            }
            if (op == "control_repeat") {
                processInput(stmt, "TIMES");
                walkList(substackStartId(stmt, "SUBSTACK"));
                return;
            }
            if (op == "control_repeat_until" || op == "control_while") {
                processInput(stmt, "CONDITION");
                walkList(substackStartId(stmt, "SUBSTACK"));
                return;
            }
            if (op == "control_forever") {
                walkList(substackStartId(stmt, "SUBSTACK"));
                return;
            }
            if (op == "data_setvariableto" || op == "data_changevariableby") {
                flagVariableField(stmt, "VARIABLE", stmt.id);
                processInput(stmt, "VALUE");
                return;
            }
            if (op == "data_addtolist") {
                processInput(stmt, "ITEM");
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_deleteoflist") {
                processInput(stmt, "INDEX");
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_deletealloflist") {
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_insertatlist") {
                processInput(stmt, "ITEM");
                processInput(stmt, "INDEX");
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_replaceitemoflist") {
                processInput(stmt, "INDEX");
                flagListField(stmt, "LIST", stmt.id);
                processInput(stmt, "ITEM");
                return;
            }
            if (op == "data_itemoflist") {
                processInput(stmt, "INDEX");
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_itemnumoflist") {
                processInput(stmt, "ITEM");
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_lengthoflist") {
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_listcontainsitem") {
                flagListField(stmt, "LIST", stmt.id);
                processInput(stmt, "ITEM");
                return;
            }
            if (op == "data_showvariable" || op == "data_hidevariable") {
                flagVariableField(stmt, "VARIABLE", stmt.id);
                return;
            }
            if (op == "data_showlist" || op == "data_hidelist") {
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            if (op == "data_variable") {
                flagVariableField(stmt, "VARIABLE", stmt.id);
                return;
            }
            if (op == "data_listcontents") {
                flagListField(stmt, "LIST", stmt.id);
                return;
            }
            for (const auto& kv : stmt.inputs) {
                if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
                processInput(stmt, kv.first);
            }
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                std::string subStart = substackStartId(stmt, sub);
                if (!subStart.empty()) walkList(subStart);
            }
        };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            currentRoot = &root;
            if (!root.isProcedure && !root.loose && root.root) {
                for (const auto& kv : root.root->inputs) {
                    if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
                    processInput(*root.root, kv.first);
                }
            }
            walkList(root.bodyStart);
            currentRoot = nullptr;
        });
    }
};

// ---------------------------------------------------------------------------
// useful_position_check
// ---------------------------------------------------------------------------

class UsefulPositionCheckFinder final : public IssueFinder {
public:
    std::string name() const override { return kUsefulPositionCheck; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        bool inCondition = false;

        auto containsCritical = [](const Target& target, const Block& block,
                                   const std::string& operandInput) {
            const Input* in = getInput(block, operandInput);
            if (!in || in->blockId.empty()) return false;
            const Block* operand = target.getBlock(in->blockId);
            if (!operand) return false;
            const std::string& op = operand->opcode;
            if (op == "sensing_mousex" || op == "sensing_mousey" ||
                op == "sensing_distanceto" ||
                op == "motion_xposition" || op == "motion_yposition") {
                return true;
            }
            if (op == "sensing_of") {
                std::string property = getFieldValue(*operand, "PROPERTY");
                return property == "x position" || property == "y position";
            }
            return false;
        };

        std::function<void(const RootInfo&, const Block&)> visitExpr;
        std::function<void(const RootInfo&, const std::string&)> walkList;
        std::function<void(const RootInfo&, const Block&)> visitStmt;

        visitExpr = [&](const RootInfo& root, const Block& expr) {
            const std::string& op = expr.opcode;
            if (op == "operator_gt" || op == "operator_lt") {
                if (inCondition) {
                    if (containsCritical(*root.target, expr, "OPERAND1") ||
                        containsCritical(*root.target, expr, "OPERAND2")) {
                        addPerfumeIssue(out, kUsefulPositionCheck, IssueSeverity::Medium,
                                        *root.target, root.id, expr.id);
                    }
                }
                return;
            }
            for (const auto& kv : expr.inputs) {
                if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
                if (kv.second.blockId.empty()) continue;
                const Block* child = root.target->getBlock(kv.second.blockId);
                if (child) visitExpr(root, *child);
            }
        };

        auto visitCondition = [&](const RootInfo& root, const Block& stmt) {
            const Block* cond = getInputBlock(*root.target, stmt, "CONDITION");
            if (cond) visitExpr(root, *cond);
        };

        visitStmt = [&](const RootInfo& root, const Block& stmt) {
            const std::string& op = stmt.opcode;
            if (op == "control_wait_until") {
                inCondition = true;
                visitCondition(root, stmt);
                inCondition = false;
                return;
            }
            if (op == "control_repeat_until") {
                inCondition = true;
                visitCondition(root, stmt);
                inCondition = false;
                return;
            }
            if (op == "control_if" || op == "control_if_else") {
                inCondition = true;
                visitCondition(root, stmt);
                inCondition = false;
                return;
            }
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                std::string subStart = substackStartId(stmt, sub);
                if (!subStart.empty()) walkList(root, subStart);
            }
        };

        walkList = [&](const RootInfo& root, const std::string& startId) {
            for (const Block* stmt : directStatements(*root.target, startId)) {
                visitStmt(root, *stmt);
            }
        };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            walkList(root, root.bodyStart);
        });
    }
};

// ---------------------------------------------------------------------------
// valid_termination
// ---------------------------------------------------------------------------

class ValidTerminationConditionFinder final : public IssueFinder {
public:
    std::string name() const override { return kValidTermination; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::function<void(const RootInfo&, const std::string&)> walkList = [&](const RootInfo& root,
                                                                                 const std::string& startId) {
            for (const Block* stmt : directStatements(*root.target, startId)) {
                if (stmt->opcode == "control_repeat_until") {
                    if (conditionSpecified(*root.target, *stmt)) {
                        addPerfumeIssue(out, kValidTermination, IssueSeverity::Low,
                                        *root.target, root.id, stmt->id);
                    }
                }
                for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                    std::string subStart = substackStartId(*stmt, sub);
                    if (!subStart.empty()) walkList(root, subStart);
                }
            }
        };

        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            walkList(root, root.bodyStart);
        });
    }
};

// ---------------------------------------------------------------------------
// waiting_check_stop
// ---------------------------------------------------------------------------

class WaitingCheckToStopFinder final : public IssueFinder {
public:
    std::string name() const override { return kWaitingCheckStop; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& root) {
            const std::vector<const Block*> stmts = directStatements(*root.target, root.bodyStart);
            if (stmts.size() < 2) return;
            const Block* wait = nullptr;
            for (size_t i = 0; i + 1 < stmts.size(); ++i) {
                const Block* stmt = stmts[i];
                if (stmt->opcode == "control_wait_until" &&
                    conditionSpecified(*root.target, *stmt)) {
                    wait = stmt;
                    break;
                }
            }
            if (!wait) return;
            const Block* last = stmts.back();
            if (last->opcode == "control_stop" &&
                getFieldValue(*last, "STOP_OPTION") == "all") {
                addPerfumeIssue(out, kWaitingCheckStop, IssueSeverity::Medium,
                                *root.target, root.id, wait->id);
            }
        });
    }
};

} // namespace

void registerPerfumesPart2(FinderList& out) {
    out.push_back(std::make_unique<MatchingParameterFinder>());
    out.push_back(std::make_unique<MouseFollowerFinder>());
    out.push_back(std::make_unique<MovementInLoopFinder>());
    out.push_back(std::make_unique<NestedConditionalChecksFinder>());
    out.push_back(std::make_unique<NestedLoopsPerfumeFinder>());
    out.push_back(std::make_unique<ObjectFollowerFinder>());
    out.push_back(std::make_unique<ParallelisationFinder>());
    out.push_back(std::make_unique<ResponsiveLoopSensingFinder>());
    out.push_back(std::make_unique<SaySoundSynchronisationFinder>());
    out.push_back(std::make_unique<TimerFinder>());
    out.push_back(std::make_unique<UsedVariablesFinder>());
    out.push_back(std::make_unique<UsefulPositionCheckFinder>());
    out.push_back(std::make_unique<ValidTerminationConditionFinder>());
    out.push_back(std::make_unique<WaitingCheckToStopFinder>());
}

} // namespace xyo::lint
