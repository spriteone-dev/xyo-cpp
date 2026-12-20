#include "xyo_lint/ast.hpp"
#include "xyo_lint/issue.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {
namespace {

constexpr const char* kAmbiguousCustomBlockSignature = "ambiguous_custom_block_signature";
constexpr const char* kAmbiguousParameterNameUsed = "ambiguous_parameter_name_used";
constexpr const char* kBlockingIfElse = "blocking_if_else";
constexpr const char* kBlockingIfElseInsideLoop = "blocking_if_else_inside_loop";
constexpr const char* kCallWithoutDefinition = "call_without_definition";
constexpr const char* kComparingLiterals = "comparing_literals";
constexpr const char* kCustomBlockWithForever = "custom_block_with_forever";
constexpr const char* kCustomBlockWithTermination = "custom_block_with_termination";
constexpr const char* kEndlessRecursion = "endless_recursion";
constexpr const char* kEndlessRecursionProcedure = "endless_recursion_procedure";
constexpr const char* kEndlessRecursionBroadcast = "endless_recursion_broadcast";
constexpr const char* kExpressionAsTouchingOrColor = "expression_as_touching_or_color";
constexpr const char* kFloatingPointComparison = "floating_point_comparison";
constexpr const char* kForeverInsideIf = "forever_inside_if";
constexpr const char* kForeverInsideLoop = "forever_inside_loop";

std::string normalizeProccode(std::string s) {
    size_t pos = 0;
    while ((pos = s.find("%n", pos)) != std::string::npos) {
        s.replace(pos, 2, "%s");
        pos += 2;
    }
    return s;
}

std::string replaceProcedureParams(const std::string& proccode) {
    std::string replaced = proccode;
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        if (from.empty()) return;
        size_t pos = 0;
        while ((pos = replaced.find(from, pos)) != std::string::npos) {
            replaced.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replaceAll("%s", "()");
    replaceAll("%b", "<>");
    replaceAll("%n", "()");
    std::string collapsed;
    bool pendingSpace = false;
    for (char c : replaced) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            pendingSpace = !collapsed.empty();
        } else {
            if (pendingSpace) {
                collapsed.push_back(' ');
                pendingSpace = false;
            }
            collapsed.push_back(c);
        }
    }
    return collapsed;
}

bool isVariableOrListLiteral(const Input& in) {
    return in.isLiteral && (in.literalType == 12 || in.literalType == 13);
}

bool isComparisonLiteral(const Input& in) {
    if (!in.isLiteral) return false;
    switch (in.literalType) {
        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
        case 10:
        case 11:
            return true;
        default:
            return false;
    }
}

bool isColorLiteralInput(const Input* in) {
    if (!in || !in->isLiteral || in->literalType != 9) return false;
    return in->literalValue.size() == 7 && in->literalValue[0] == '#';
}

bool isShadowRoot(const Block& b) {
    return b.shadow || isShadowOpcode(b.opcode);
}

std::string substackId(const Block& b, const char* inputName) {
    const Input* in = getInput(b, inputName);
    if (!in) return {};
    return in->blockId;
}

std::vector<const Block*> stmtSequence(const Target& target, const std::string& firstId) {
    std::vector<const Block*> out;
    std::unordered_set<std::string> seen;
    std::string cur = firstId;
    while (!cur.empty() && seen.insert(cur).second) {
        const Block* b = target.getBlock(cur);
        if (!b) break;
        if (isShadowOpcode(b->opcode) || b->opcode == "procedures_definition" ||
            b->opcode == "procedures_prototype") {
            if (out.empty()) return {};
            return {};
        }
        if (b->shadow &&
            (b->opcode == "argument_reporter_string_number" ||
             b->opcode == "argument_reporter_boolean")) {
            return {};
        }
        out.push_back(b);
        cur = b->next;
    }
    return out;
}

struct ProcDef {
    std::string defBlockId;
    std::string proccode;
    std::string normalizedProccode;
    std::vector<std::string> argNames;
    std::string bodyFirstId;
};

std::vector<ProcDef> collectProcDefs(const Target& target) {
    std::vector<ProcDef> out;
    std::unordered_set<std::string> seen;

    auto extract = [&](const std::string& defId, const ProcedureInfo* info) {
        if (defId.empty() || !seen.insert(defId).second) return;
        ProcDef p;
        p.defBlockId = defId;
        const Block* def = target.getBlock(defId);
        const Block* proto = nullptr;
        if (def) proto = getInputBlock(target, *def, "custom_block");
        if (info) {
            p.proccode = info->proccode;
            p.argNames = info->argNames;
            p.bodyFirstId = info->bodyFirstBlockId;
        }
        if (p.proccode.empty()) {
            if (proto) p.proccode = proto->mutation.proccode;
            else if (def) p.proccode = def->mutation.proccode;
        }
        if (p.argNames.empty()) {
            if (proto && !proto->mutation.argumentNames.empty()) {
                p.argNames = proto->mutation.argumentNames;
            } else if (def && !def->mutation.argumentNames.empty()) {
                p.argNames = def->mutation.argumentNames;
            }
        }
        if (p.bodyFirstId.empty() && def) p.bodyFirstId = def->next;
        p.normalizedProccode = normalizeProccode(p.proccode);
        out.push_back(std::move(p));
    };

    for (const auto& pi : target.procedures) {
        extract(pi.defBlockId, &pi);
    }

    std::vector<std::string> candidateIds;
    std::unordered_set<std::string> ordered;
    for (const auto& id : target.blockOrder) {
        const Block* b = target.getBlock(id);
        if (b && b->opcode == "procedures_definition") {
            candidateIds.push_back(id);
            ordered.insert(id);
        }
    }
    std::vector<std::string> remaining;
    for (const auto& [id, b] : target.blocks) {
        if (b.opcode == "procedures_definition" && ordered.count(id) == 0) {
            remaining.push_back(id);
        }
    }
    std::sort(remaining.begin(), remaining.end());
    candidateIds.insert(candidateIds.end(), remaining.begin(), remaining.end());
    for (const auto& id : candidateIds) extract(id, nullptr);

    return out;
}

struct Entity {
    bool isProcedure = false;
    std::string rootId;
    std::string firstStmtId;
    ProcDef proc;
};

std::vector<std::string> collectScriptRootIds(const Target& target) {
    std::vector<std::string> ids;
    std::unordered_set<std::string> seen;
    auto add = [&](const std::string& id) {
        if (id.empty() || !seen.insert(id).second) return;
        if (target.getBlock(id)) ids.push_back(id);
    };
    for (const auto& id : target.scripts) add(id);
    for (const auto& id : target.blockOrder) {
        const Block* b = target.getBlock(id);
        if (b && b->topLevel) add(id);
    }
    std::vector<std::string> remaining;
    for (const auto& [id, b] : target.blocks) {
        if (b.topLevel && seen.count(id) == 0) remaining.push_back(id);
    }
    std::sort(remaining.begin(), remaining.end());
    for (const auto& id : remaining) add(id);
    return ids;
}

std::vector<Entity> collectEntities(const Target& target, bool ignoreLooseBlocks) {
    std::vector<Entity> out;
    std::unordered_set<std::string> procIds;
    for (const auto& p : collectProcDefs(target)) {
        Entity e;
        e.isProcedure = true;
        e.rootId = p.defBlockId;
        e.firstStmtId = p.bodyFirstId;
        e.proc = p;
        procIds.insert(p.defBlockId);
        out.push_back(std::move(e));
    }
    for (const auto& sid : collectScriptRootIds(target)) {
        if (procIds.count(sid) > 0) continue;
        const Block* root = target.getBlock(sid);
        if (!root) continue;
        if (root->opcode == "procedures_definition") continue;
        if (isShadowRoot(*root)) continue;
        bool hat = isHatBlock(root->opcode);
        if (ignoreLooseBlocks && !hat) continue;
        Entity e;
        e.isProcedure = false;
        e.rootId = sid;
        e.firstStmtId = hat ? root->next : sid;
        out.push_back(std::move(e));
    }
    return out;
}

void addIssue(std::vector<Issue>& out, const Target& target, const char* finderName,
              IssueSeverity severity, const std::string& scriptId, const std::string& blockId,
              const std::string& hintOverride = {}) {
    Issue iss;
    iss.finderName = finderName;
    iss.type = IssueType::Bug;
    iss.severity = severity;
    iss.actorName = target.name;
    iss.scriptId = scriptId;
    iss.blockId = blockId;
    iss.hint = hintOverride.empty() ? std::string(finderName) : hintOverride;
    out.push_back(std::move(iss));
}

void walkExprAll(const Target& target, const std::string& blockId,
                 std::unordered_set<std::string>& visited,
                 const std::function<void(const Block&)>& fn) {
    if (blockId.empty() || !visited.insert(blockId).second) return;
    const Block* b = target.getBlock(blockId);
    if (!b) return;
    fn(*b);
    for (const auto& [name, in] : b->inputs) {
        if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
        if (!in.blockId.empty()) walkExprAll(target, in.blockId, visited, fn);
    }
}

void walkStmtAll(const Target& target, const std::string& firstId,
                 std::unordered_set<std::string>& visited,
                 const std::function<void(const Block&)>& fn) {
    std::string cur = firstId;
    while (!cur.empty() && visited.insert(cur).second) {
        const Block* b = target.getBlock(cur);
        if (!b) break;
        fn(*b);
        for (const auto& [name, in] : b->inputs) {
            if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
            if (!in.blockId.empty()) walkExprAll(target, in.blockId, visited, fn);
        }
        for (const char* subName : {"SUBSTACK", "SUBSTACK2"}) {
            const Input* in = getInput(*b, subName);
            if (in && !in->blockId.empty()) {
                walkStmtAll(target, in->blockId, visited, fn);
            }
        }
        cur = b->next;
    }
}

void forEachEntityBlock(const Target& target, const Entity& entity,
                        const std::function<void(const Block&)>& fn) {
    std::unordered_set<std::string> visited;
    walkStmtAll(target, entity.firstStmtId, visited, fn);
}

// ---------------------------------------------------------------------------
// 1. AmbiguousCustomBlockSignature
// ---------------------------------------------------------------------------
class AmbiguousCustomBlockSignatureFinder final : public IssueFinder {
public:
    std::string name() const override { return kAmbiguousCustomBlockSignature; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool) const override {
        for (const auto& target : program.targets) {
            const auto procs = collectProcDefs(target);
            for (const auto& p : procs) {
                if (p.bodyFirstId.empty() || !target.getBlock(p.bodyFirstId)) continue;
                bool duplicate = false;
                for (const auto& other : procs) {
                    if (other.defBlockId == p.defBlockId) continue;
                    if (other.normalizedProccode == p.normalizedProccode) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) {
                    addIssue(out, target, kAmbiguousCustomBlockSignature, IssueSeverity::Medium,
                             p.defBlockId, p.defBlockId);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 2. AmbiguousParameterNameUsed
// ---------------------------------------------------------------------------
bool isFixedAttributeName(const std::string& property) {
    return property == "y position" || property == "x position" || property == "direction" ||
           property == "costume #" || property == "costume name" || property == "size" ||
           property == "volume" || property == "backdrop name" || property == "backdrop #";
}

bool blockUsesStrId(const Target& target, const Block& b,
                    const std::unordered_set<std::string>& names) {
    auto matches = [&](const std::string& value) { return names.count(value) > 0; };

    if (b.opcode == "argument_reporter_string_number" ||
        b.opcode == "argument_reporter_boolean") {
        if (matches(getFieldValue(b, "VALUE"))) return true;
    }
    if (b.opcode == "procedures_call") {
        if (matches(normalizeProccode(b.mutation.proccode))) return true;
    }
    if (b.opcode == "sensing_of") {
        const std::string property = getFieldValue(b, "PROPERTY");
        if (!isFixedAttributeName(property) && matches(property)) return true;
    }
    if (b.opcode == "sensing_of_object_menu") {
        if (matches(getFieldValue(b, "OBJECT"))) return true;
    }
    if (b.opcode == "looks_costume") {
        if (matches(getFieldValue(b, "COSTUME"))) return true;
    }
    if (b.opcode == "looks_backdrops") {
        const std::string value = getFieldValue(b, "BACKDROP");
        if (value != "next backdrop" && value != "previous backdrop" &&
            value != "random backdrop" && matches(value)) {
            return true;
        }
    }
    if (b.opcode == "sound_sounds_menu") {
        if (matches(getFieldValue(b, "SOUND_MENU"))) return true;
    }
    if (b.opcode == "motion_goto_menu" || b.opcode == "motion_glideto_menu") {
        const std::string value = getFieldValue(b, "TO");
        if (value != "_mouse_" && value != "_random_" && matches(value)) return true;
    }
    if (b.opcode == "motion_pointtowards_menu") {
        const std::string value = getFieldValue(b, "TOWARDS");
        if (value != "_mouse_" && value != "_random_" && matches(value)) return true;
    }
    if (b.opcode == "sensing_distancetomenu") {
        const std::string value = getFieldValue(b, "DISTANCETOMENU");
        if (value != "_mouse_" && value != "_random_" && matches(value)) return true;
    }
    if (b.opcode == "control_create_clone_of_menu") {
        const std::string value = getFieldValue(b, "CLONE_OPTION");
        if (value != "_myself_" && matches(value)) return true;
    }

    auto varIt = b.fields.find("VARIABLE");
    if (varIt != b.fields.end()) {
        if (matches(varIt->second.value)) return true;
        if (matches(target.name)) return true;
    }
    auto listIt = b.fields.find("LIST");
    if (listIt != b.fields.end()) {
        if (matches(listIt->second.value)) return true;
        if (matches(target.name)) return true;
    }
    for (const auto& [inName, in] : b.inputs) {
        (void)inName;
        if (isVariableOrListLiteral(in) && matches(in.literalValue)) return true;
    }
    return false;
}

class AmbiguousParameterNameUsedFinder final : public IssueFinder {
public:
    std::string name() const override { return kAmbiguousParameterNameUsed; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool) const override {
        for (const auto& target : program.targets) {
            for (const auto& p : collectProcDefs(target)) {
                if (p.bodyFirstId.empty() || stmtSequence(target, p.bodyFirstId).empty()) continue;
                std::vector<std::string> duplicates;
                for (size_t i = 0; i < p.argNames.size(); ++i) {
                    for (size_t j = i + 1; j < p.argNames.size(); ++j) {
                        if (p.argNames[i] == p.argNames[j]) {
                            if (std::find(duplicates.begin(), duplicates.end(), p.argNames[i]) ==
                                duplicates.end()) {
                                duplicates.push_back(p.argNames[i]);
                            }
                        }
                    }
                }
                if (duplicates.empty()) continue;
                std::unordered_set<std::string> names(duplicates.begin(), duplicates.end());
                bool used = false;
                std::unordered_set<std::string> visited;
                walkStmtAll(target, p.bodyFirstId, visited, [&](const Block& b) {
                    if (!used && blockUsesStrId(target, b, names)) used = true;
                });
                if (used) {
                    addIssue(out, target, kAmbiguousParameterNameUsed, IssueSeverity::Medium,
                             p.defBlockId, p.defBlockId);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 3. BlockingIfElse
// ---------------------------------------------------------------------------
bool isTerminatingStop(const Block& b) {
    if (b.opcode == "control_delete_this_clone") return true;
    if (b.opcode != "control_stop") return false;
    const std::string opt = getFieldValue(b, "STOP_OPTION");
    return opt == "all" || opt == "this script";
}

bool isBlockingSequence(const Target& target, const std::string& firstId) {
    const auto seq = stmtSequence(target, firstId);
    if (seq.empty()) return false;
    for (const Block* b : seq) {
        if (!b) continue;
        if (b->opcode == "control_forever" || isTerminatingStop(*b)) return true;
        if (b->opcode == "control_if_else") {
            if (isBlockingSequence(target, substackId(*b, "SUBSTACK")) &&
                isBlockingSequence(target, substackId(*b, "SUBSTACK2"))) {
                return true;
            }
        }
    }
    return false;
}

void traverseBlockingIfElse(const Target& target, const std::string& firstId, int& loopCounter,
                            const std::string& entityRoot, std::vector<Issue>& out) {
    const auto seq = stmtSequence(target, firstId);
    if (seq.empty()) return;

    for (size_t i = 0; i < seq.size(); ++i) {
        const Block* b = seq[i];
        if (!b) continue;
        if (b->opcode != "control_if_else") continue;
        if (!(loopCounter > 0 || i + 1 < seq.size())) continue;
        if (isBlockingSequence(target, substackId(*b, "SUBSTACK")) &&
            isBlockingSequence(target, substackId(*b, "SUBSTACK2"))) {
            const bool hasFollowing = i + 1 < seq.size();
            addIssue(out, target, kBlockingIfElse, IssueSeverity::Medium, entityRoot, b->id,
                     hasFollowing ? std::string(kBlockingIfElse)
                                  : std::string(kBlockingIfElseInsideLoop));
        }
    }

    for (const Block* b : seq) {
        if (!b) continue;
        if (b->opcode == "control_repeat" || b->opcode == "control_repeat_until" ||
            b->opcode == "control_forever") {
            ++loopCounter;
            traverseBlockingIfElse(target, substackId(*b, "SUBSTACK"), loopCounter, entityRoot, out);
            --loopCounter;
        } else if (b->opcode == "control_if" || b->opcode == "control_if_else") {
            traverseBlockingIfElse(target, substackId(*b, "SUBSTACK"), loopCounter, entityRoot, out);
            if (b->opcode == "control_if_else") {
                traverseBlockingIfElse(target, substackId(*b, "SUBSTACK2"), loopCounter,
                                       entityRoot, out);
            }
        }
    }
}

class BlockingIfElseFinder final : public IssueFinder {
public:
    std::string name() const override { return kBlockingIfElse; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                int loopCounter = 0;
                traverseBlockingIfElse(target, e.firstStmtId, loopCounter, e.rootId, out);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 4. CallWithoutDefinition
// ---------------------------------------------------------------------------
class CallWithoutDefinitionFinder final : public IssueFinder {
public:
    std::string name() const override { return kCallWithoutDefinition; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            std::unordered_set<std::string> defined;
            for (const auto& p : collectProcDefs(target)) {
                defined.insert(p.normalizedProccode);
            }
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                forEachEntityBlock(target, e, [&](const Block& b) {
                    if (b.opcode != "procedures_call") return;
                    const std::string callName = normalizeProccode(b.mutation.proccode);
                    if (callName.empty()) return;
                    if (defined.count(callName) == 0) {
                        addIssue(out, target, kCallWithoutDefinition, IssueSeverity::Low,
                                 e.rootId, b.id, replaceProcedureParams(callName));
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 5. ComparingLiterals
// ---------------------------------------------------------------------------
class ComparingLiteralsFinder final : public IssueFinder {
public:
    std::string name() const override { return kComparingLiterals; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                forEachEntityBlock(target, e, [&](const Block& b) {
                    if (b.opcode != "operator_equals" && b.opcode != "operator_lt" &&
                        b.opcode != "operator_gt") {
                        return;
                    }
                    const Input* op1 = getInput(b, "OPERAND1");
                    const Input* op2 = getInput(b, "OPERAND2");
                    if (!op1 || !op2) return;
                    if (isComparisonLiteral(*op1) && isComparisonLiteral(*op2)) {
                        addIssue(out, target, kComparingLiterals, IssueSeverity::High,
                                 e.rootId, b.id);
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 6. CustomBlockWithForever
// ---------------------------------------------------------------------------
struct CallCandidate {
    const Block* block = nullptr;
    std::string rootId;
};

void collectCallsAndForever(const Target& target, const std::string& firstId,
                            bool insideProcedure, const std::string& procName,
                            std::vector<std::string>& proceduresWithForever,
                            std::vector<CallCandidate>& candidates,
                            const std::string& rootId) {
    const auto seq = stmtSequence(target, firstId);
    if (seq.empty()) return;

    for (size_t i = 0; i + 1 < seq.size(); ++i) {
        if (seq[i] && seq[i]->opcode == "procedures_call") {
            candidates.push_back({seq[i], rootId});
        }
    }

    for (const Block* b : seq) {
        if (!b) continue;
        if (insideProcedure && b->opcode == "control_forever") {
            proceduresWithForever.push_back(procName);
        }
        if (b->opcode == "control_if") {
            collectCallsAndForever(target, substackId(*b, "SUBSTACK"), insideProcedure, procName,
                                   proceduresWithForever, candidates, rootId);
        } else if (b->opcode == "control_if_else") {
            collectCallsAndForever(target, substackId(*b, "SUBSTACK"), insideProcedure, procName,
                                   proceduresWithForever, candidates, rootId);
            collectCallsAndForever(target, substackId(*b, "SUBSTACK2"), insideProcedure, procName,
                                   proceduresWithForever, candidates, rootId);
        } else if (b->opcode == "control_repeat" || b->opcode == "control_repeat_until" ||
                   b->opcode == "control_forever") {
            collectCallsAndForever(target, substackId(*b, "SUBSTACK"), insideProcedure, procName,
                                   proceduresWithForever, candidates, rootId);
        }
    }
}

class CustomBlockWithForeverFinder final : public IssueFinder {
public:
    std::string name() const override { return kCustomBlockWithForever; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            std::vector<std::string> proceduresWithForever;
            std::vector<CallCandidate> candidates;
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                collectCallsAndForever(target, e.firstStmtId, e.isProcedure,
                                       e.isProcedure ? e.proc.normalizedProccode : std::string(),
                                       proceduresWithForever, candidates, e.rootId);
            }
            std::unordered_set<std::string> withForever(proceduresWithForever.begin(),
                                                        proceduresWithForever.end());
            for (const auto& candidate : candidates) {
                if (!candidate.block) continue;
                const std::string name =
                    normalizeProccode(candidate.block->mutation.proccode);
                if (withForever.count(name) > 0) {
                    addIssue(out, target, kCustomBlockWithForever, IssueSeverity::Low,
                             candidate.rootId, candidate.block->id);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 7. CustomBlockWithTermination
// ---------------------------------------------------------------------------
void collectCallsAndTermination(const Target& target, const std::string& firstId,
                                bool insideProcedure, const std::string& procName,
                                int& ifCounter, bool& afterWaitUntil,
                                std::vector<std::string>& proceduresWithTermination,
                                std::vector<CallCandidate>& candidates,
                                const std::string& rootId) {
    const auto seq = stmtSequence(target, firstId);
    if (seq.empty()) return;

    for (size_t i = 0; i + 1 < seq.size(); ++i) {
        if (seq[i] && seq[i]->opcode == "procedures_call") {
            candidates.push_back({seq[i], rootId});
        }
    }

    for (const Block* b : seq) {
        if (!b) continue;
        if (b->opcode == "control_if" || b->opcode == "control_if_else") {
            ++ifCounter;
            collectCallsAndTermination(target, substackId(*b, "SUBSTACK"), insideProcedure,
                                       procName, ifCounter, afterWaitUntil,
                                       proceduresWithTermination, candidates, rootId);
            if (b->opcode == "control_if_else") {
                collectCallsAndTermination(target, substackId(*b, "SUBSTACK2"), insideProcedure,
                                           procName, ifCounter, afterWaitUntil,
                                           proceduresWithTermination, candidates, rootId);
            }
            --ifCounter;
        } else if (b->opcode == "control_repeat" || b->opcode == "control_repeat_until" ||
                   b->opcode == "control_forever") {
            collectCallsAndTermination(target, substackId(*b, "SUBSTACK"), insideProcedure,
                                       procName, ifCounter, afterWaitUntil,
                                       proceduresWithTermination, candidates, rootId);
        } else if (b->opcode == "control_wait_until") {
            afterWaitUntil = true;
        } else if (b->opcode == "control_delete_this_clone") {
            if (insideProcedure && ifCounter == 0 && !afterWaitUntil) {
                proceduresWithTermination.push_back(procName);
            }
        } else if (b->opcode == "control_stop") {
            if (getFieldValue(*b, "STOP_OPTION") == "all" && insideProcedure &&
                ifCounter == 0 && !afterWaitUntil) {
                proceduresWithTermination.push_back(procName);
            }
        }
    }
}

class CustomBlockWithTerminationFinder final : public IssueFinder {
public:
    std::string name() const override { return kCustomBlockWithTermination; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            std::vector<std::string> proceduresWithTermination;
            std::vector<CallCandidate> candidates;
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                int ifCounter = 0;
                bool afterWaitUntil = false;
                collectCallsAndTermination(
                    target, e.firstStmtId, e.isProcedure,
                    e.isProcedure ? e.proc.normalizedProccode : std::string(), ifCounter,
                    afterWaitUntil, proceduresWithTermination, candidates, e.rootId);
            }
            std::unordered_set<std::string> withTermination(proceduresWithTermination.begin(),
                                                            proceduresWithTermination.end());
            for (const auto& candidate : candidates) {
                if (!candidate.block) continue;
                const std::string name =
                    normalizeProccode(candidate.block->mutation.proccode);
                if (withTermination.count(name) > 0) {
                    addIssue(out, target, kCustomBlockWithTermination, IssueSeverity::Low,
                             candidate.rootId, candidate.block->id);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 8. EndlessRecursion
// ---------------------------------------------------------------------------
std::optional<std::string> broadcastLiteralMessage(const Block& b) {
    const Input* in = getInput(b, "BROADCAST_INPUT");
    if (!in || !in->isLiteral) return std::nullopt;
    if (in->literalType == 9 || in->literalType == 10 || in->literalType == 11) {
        return in->literalValue;
    }
    return std::nullopt;
}

struct EndlessRecursionState {
    bool insideProcedure = false;
    std::string procedureName;
    bool insideBroadcastReception = false;
    std::string messageName;
    int loopIfCounter = 0;
};

void traverseEndlessRecursion(const Target& target, const std::string& firstId,
                              EndlessRecursionState& state, const std::string& rootId,
                              std::vector<Issue>& out) {
    const auto seq = stmtSequence(target, firstId);
    for (const Block* b : seq) {
        if (!b) continue;
        if (state.insideProcedure && b->opcode == "procedures_call" &&
            state.loopIfCounter == 0) {
            const std::string callName = normalizeProccode(b->mutation.proccode);
            if (callName == state.procedureName) {
                addIssue(out, target, kEndlessRecursion, IssueSeverity::High, rootId,
                         b->id, kEndlessRecursionProcedure);
            }
        }
        if (state.insideBroadcastReception && state.loopIfCounter == 0 &&
            (b->opcode == "event_broadcast" || b->opcode == "event_broadcastandwait")) {
            const auto message = broadcastLiteralMessage(*b);
            if (message && *message == state.messageName) {
                addIssue(out, target, kEndlessRecursion, IssueSeverity::High, rootId,
                         b->id, kEndlessRecursionBroadcast);
            }
        }

        if (b->opcode == "control_if") {
            ++state.loopIfCounter;
            traverseEndlessRecursion(target, substackId(*b, "SUBSTACK"), state, rootId, out);
            --state.loopIfCounter;
        } else if (b->opcode == "control_if_else") {
            ++state.loopIfCounter;
            traverseEndlessRecursion(target, substackId(*b, "SUBSTACK"), state, rootId, out);
            traverseEndlessRecursion(target, substackId(*b, "SUBSTACK2"), state, rootId, out);
            --state.loopIfCounter;
        } else if (b->opcode == "control_repeat" || b->opcode == "control_repeat_until" ||
                   b->opcode == "control_forever") {
            traverseEndlessRecursion(target, substackId(*b, "SUBSTACK"), state, rootId, out);
        }
    }
}

class EndlessRecursionFinder final : public IssueFinder {
public:
    std::string name() const override { return kEndlessRecursion; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                EndlessRecursionState state;
                if (e.isProcedure) {
                    state.insideProcedure = true;
                    state.procedureName = e.proc.normalizedProccode;
                } else {
                    const Block* root = target.getBlock(e.rootId);
                    if (root && root->opcode == "event_whenbroadcastreceived") {
                        state.insideBroadcastReception = true;
                        state.messageName = getFieldValue(*root, "BROADCAST_OPTION");
                    }
                }
                traverseEndlessRecursion(target, e.firstStmtId, state, e.rootId, out);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 9. ExpressionAsTouchingOrColor
// ---------------------------------------------------------------------------
bool hasValidTouchingMenu(const Target& target, const Block& b) {
    const Input* in = getInput(b, "TOUCHINGOBJECTMENU");
    if (!in) return false;
    if (in->shadowType != 1) return false;
    if (in->blockId.empty()) return false;
    const Block* menu = target.getBlock(in->blockId);
    if (!menu) return false;
    return menu->fields.find("TOUCHINGOBJECTMENU") != menu->fields.end();
}

void walkTouchExpr(const Target& target, const std::string& blockId,
                   std::unordered_set<std::string>& visited,
                   const std::function<void(const Block&)>& fn) {
    if (blockId.empty() || !visited.insert(blockId).second) return;
    const Block* b = target.getBlock(blockId);
    if (!b) return;
    fn(*b);
    if (b->opcode == "sensing_touchingobject") return;
    for (const auto& [name, in] : b->inputs) {
        if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
        if (!in.blockId.empty()) walkTouchExpr(target, in.blockId, visited, fn);
    }
}

void walkTouchStmt(const Target& target, const std::string& firstId,
                   std::unordered_set<std::string>& visited,
                   const std::function<void(const Block&)>& fn) {
    std::string cur = firstId;
    while (!cur.empty() && visited.insert(cur).second) {
        const Block* b = target.getBlock(cur);
        if (!b) break;
        fn(*b);
        if (b->opcode != "sensing_touchingobject") {
            for (const auto& [name, in] : b->inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                if (!in.blockId.empty()) walkTouchExpr(target, in.blockId, visited, fn);
            }
        }
        for (const char* subName : {"SUBSTACK", "SUBSTACK2"}) {
            const Input* in = getInput(*b, subName);
            if (in && !in->blockId.empty()) {
                walkTouchStmt(target, in->blockId, visited, fn);
            }
        }
        cur = b->next;
    }
}

class ExpressionAsTouchingOrColorFinder final : public IssueFinder {
public:
    std::string name() const override { return kExpressionAsTouchingOrColor; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                std::unordered_set<std::string> visited;
                walkTouchStmt(target, e.firstStmtId, visited, [&](const Block& b) {
                    if (b.opcode == "sensing_coloristouchingcolor") {
                        const Input* c1 = getInput(b, "COLOR");
                        const Input* c2 = getInput(b, "COLOR2");
                        if (!isColorLiteralInput(c1)) {
                            addIssue(out, target, kExpressionAsTouchingOrColor,
                                     IssueSeverity::High, e.rootId, b.id);
                        }
                        if (!isColorLiteralInput(c2)) {
                            addIssue(out, target, kExpressionAsTouchingOrColor,
                                     IssueSeverity::High, e.rootId, b.id);
                        }
                    } else if (b.opcode == "sensing_touchingcolor") {
                        const Input* color = getInput(b, "COLOR");
                        if (!isColorLiteralInput(color)) {
                            addIssue(out, target, kExpressionAsTouchingOrColor,
                                     IssueSeverity::High, e.rootId, b.id);
                        }
                    } else if (b.opcode == "sensing_touchingobject") {
                        if (!hasValidTouchingMenu(target, b)) {
                            addIssue(out, target, kExpressionAsTouchingOrColor,
                                     IssueSeverity::High, e.rootId, b.id);
                        }
                    } else if (b.opcode == "pen_setPenColorToColor") {
                        const Input* color = getInput(b, "COLOR");
                        if (!isColorLiteralInput(color)) {
                            addIssue(out, target, kExpressionAsTouchingOrColor,
                                     IssueSeverity::High, e.rootId, b.id);
                        }
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 10. FloatingPointComparison
// ---------------------------------------------------------------------------
bool isUnsafeFloatingPointOperand(const std::string& opcode) {
    return opcode == "sensing_mousex" || opcode == "sensing_mousey" ||
           opcode == "sensing_distanceto" || opcode == "motion_xposition" ||
           opcode == "motion_yposition" || opcode == "motion_direction" ||
           opcode == "sound_volume" || opcode == "sensing_timer" ||
           opcode == "sensing_loudness" || opcode == "sensing_dayssince2000";
}

bool isSafeFloatingPointBlock(const Target& target, const Block& b) {
    if (isUnsafeFloatingPointOperand(b.opcode)) return false;
    if (b.opcode == "sensing_of") {
        const std::string property = getFieldValue(b, "PROPERTY");
        if (property == "x position" || property == "y position" ||
            property == "direction" || property == "volume") {
            return false;
        }
        return true;
    }
    for (const auto& [name, in] : b.inputs) {
        if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
        if (in.blockId.empty()) continue;
        const Block* child = target.getBlock(in.blockId);
        if (child && !isSafeFloatingPointBlock(target, *child)) return false;
    }
    return true;
}

bool isSafeFloatingPointInput(const Target& target, const Input* in) {
    if (!in || in->blockId.empty()) return true;
    const Block* b = target.getBlock(in->blockId);
    if (!b) return true;
    return isSafeFloatingPointBlock(target, *b);
}

bool checkFloatingPointEquals(const Target& target, const Block& b) {
    const Input* op1 = getInput(b, "OPERAND1");
    const Input* op2 = getInput(b, "OPERAND2");
    return isSafeFloatingPointInput(target, op1) && isSafeFloatingPointInput(target, op2);
}

void visitFloatingPointExpr(const Target& target, const std::string& blockId, bool inCondition,
                            const std::string& rootId, std::vector<Issue>& out,
                            std::unordered_set<std::string>& visited) {
    if (blockId.empty() || !visited.insert(blockId).second) return;
    const Block* b = target.getBlock(blockId);
    if (!b) return;

    if (b->opcode == "operator_equals" && inCondition &&
        !checkFloatingPointEquals(target, *b)) {
        addIssue(out, target, kFloatingPointComparison, IssueSeverity::High, rootId, b->id);
    }

    for (const auto& [name, in] : b->inputs) {
        if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
        if (!in.blockId.empty()) {
            visitFloatingPointExpr(target, in.blockId, inCondition, rootId, out, visited);
        }
    }
}

void visitFloatingPointSeq(const Target& target, const std::string& firstId,
                           const std::string& rootId, std::vector<Issue>& out,
                           std::unordered_set<std::string>& visited) {
    const auto seq = stmtSequence(target, firstId);
    for (const Block* b : seq) {
        if (!b) continue;
        if (!visited.insert(b->id).second) continue;

        if (b->opcode == "control_wait_until") {
            const Input* cond = getInput(*b, "CONDITION");
            if (cond && !cond->blockId.empty()) {
                visitFloatingPointExpr(target, cond->blockId, true, rootId, out, visited);
            }
        } else if (b->opcode == "control_repeat_until") {
            const Input* cond = getInput(*b, "CONDITION");
            if (cond && !cond->blockId.empty()) {
                visitFloatingPointExpr(target, cond->blockId, true, rootId, out, visited);
            }
            visitFloatingPointSeq(target, substackId(*b, "SUBSTACK"), rootId, out, visited);
        } else if (b->opcode == "control_if" || b->opcode == "control_if_else") {
            const Input* cond = getInput(*b, "CONDITION");
            if (cond && !cond->blockId.empty()) {
                visitFloatingPointExpr(target, cond->blockId, true, rootId, out, visited);
            }
            visitFloatingPointSeq(target, substackId(*b, "SUBSTACK"), rootId, out, visited);
            if (b->opcode == "control_if_else") {
                visitFloatingPointSeq(target, substackId(*b, "SUBSTACK2"), rootId, out, visited);
            }
        } else if (b->opcode == "control_repeat" || b->opcode == "control_forever") {
            for (const auto& [name, in] : b->inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                if (!in.blockId.empty()) {
                    visitFloatingPointExpr(target, in.blockId, false, rootId, out, visited);
                }
            }
            visitFloatingPointSeq(target, substackId(*b, "SUBSTACK"), rootId, out, visited);
        } else {
            for (const auto& [name, in] : b->inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                if (!in.blockId.empty()) {
                    visitFloatingPointExpr(target, in.blockId, false, rootId, out, visited);
                }
            }
        }
    }
}

class FloatingPointComparisonFinder final : public IssueFinder {
public:
    std::string name() const override { return kFloatingPointComparison; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                std::unordered_set<std::string> visited;
                visitFloatingPointSeq(target, e.firstStmtId, e.rootId, out, visited);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 11. ForeverInsideIf
// ---------------------------------------------------------------------------
struct ForeverInsideIfState {
    int ifFollowingCounter = 0;
    int ifNestingLevel = 0;
};

void visitForeverInsideIfSeq(const Target& target, const std::string& firstId,
                             bool parentIsLoop, ForeverInsideIfState& state,
                             const std::string& rootId, std::vector<Issue>& out) {
    const auto seq = stmtSequence(target, firstId);
    if (seq.empty()) return;

    int incrementedBy = 0;
    for (size_t i = 0; i < seq.size(); ++i) {
        const Block* b = seq[i];
        if (!b) continue;
        if (b->opcode == "control_if" || b->opcode == "control_if_else") {
            if (i + 1 < seq.size() || parentIsLoop) {
                ++state.ifFollowingCounter;
                ++incrementedBy;
            }
        }
    }

    for (const Block* b : seq) {
        if (!b) continue;
        if (b->opcode == "control_if") {
            ++state.ifNestingLevel;
            visitForeverInsideIfSeq(target, substackId(*b, "SUBSTACK"), false, state, rootId, out);
            --state.ifNestingLevel;
        } else if (b->opcode == "control_if_else") {
            ++state.ifNestingLevel;
            visitForeverInsideIfSeq(target, substackId(*b, "SUBSTACK"), false, state, rootId, out);
            visitForeverInsideIfSeq(target, substackId(*b, "SUBSTACK2"), false, state, rootId, out);
            --state.ifNestingLevel;
        } else if (b->opcode == "control_forever") {
            if (state.ifNestingLevel > 0 && state.ifFollowingCounter > 0) {
                addIssue(out, target, kForeverInsideIf, IssueSeverity::Medium, rootId, b->id);
            }
            visitForeverInsideIfSeq(target, substackId(*b, "SUBSTACK"), true, state, rootId, out);
        } else if (b->opcode == "control_repeat" || b->opcode == "control_repeat_until") {
            visitForeverInsideIfSeq(target, substackId(*b, "SUBSTACK"), true, state, rootId, out);
        }
    }

    if (incrementedBy > 0) state.ifFollowingCounter -= incrementedBy;
}

class ForeverInsideIfFinder final : public IssueFinder {
public:
    std::string name() const override { return kForeverInsideIf; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                ForeverInsideIfState state;
                visitForeverInsideIfSeq(target, e.firstStmtId, false, state, e.rootId, out);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 12. ForeverInsideLoop
// ---------------------------------------------------------------------------
struct ForeverInsideLoopState {
    bool blocksAfter = false;
    bool blocksBefore = false;
    bool insideIfElse = false;
    int loopDepth = 0;
};

void checkLoopPosition(ForeverInsideLoopState& state, size_t index, size_t listSize) {
    if (state.loopDepth > 0 && index > 0) state.blocksBefore = true;
    if (index + 1 < listSize) state.blocksAfter = true;
}

void visitForeverInsideLoopSeq(const Target& target, const std::string& firstId,
                               ForeverInsideLoopState& state, const std::string& rootId,
                               std::vector<Issue>& out) {
    const auto seq = stmtSequence(target, firstId);
    for (size_t idx = 0; idx < seq.size(); ++idx) {
        const Block* b = seq[idx];
        if (!b) continue;

        if (b->opcode == "control_repeat_until") {
            checkLoopPosition(state, idx, seq.size());
            ++state.loopDepth;
            visitForeverInsideLoopSeq(target, substackId(*b, "SUBSTACK"), state, rootId, out);
            --state.loopDepth;
        } else if (b->opcode == "control_forever") {
            checkLoopPosition(state, idx, seq.size());
            if (state.loopDepth > 0 &&
                (state.blocksAfter || state.blocksBefore || state.insideIfElse)) {
                addIssue(out, target, kForeverInsideLoop, IssueSeverity::High, rootId, b->id);
            }
            ++state.loopDepth;
            visitForeverInsideLoopSeq(target, substackId(*b, "SUBSTACK"), state, rootId, out);
            --state.loopDepth;
        } else if (b->opcode == "control_repeat") {
            ++state.loopDepth;
            checkLoopPosition(state, idx, seq.size());
            visitForeverInsideLoopSeq(target, substackId(*b, "SUBSTACK"), state, rootId, out);
            --state.loopDepth;
        } else if (b->opcode == "control_if") {
            if (state.loopDepth > 0) checkLoopPosition(state, idx, seq.size());
            visitForeverInsideLoopSeq(target, substackId(*b, "SUBSTACK"), state, rootId, out);
        } else if (b->opcode == "control_if_else") {
            state.insideIfElse = true;
            if (state.loopDepth > 0) checkLoopPosition(state, idx, seq.size());
            visitForeverInsideLoopSeq(target, substackId(*b, "SUBSTACK"), state, rootId, out);
            visitForeverInsideLoopSeq(target, substackId(*b, "SUBSTACK2"), state, rootId, out);
            state.insideIfElse = false;
        }
    }
}

class ForeverInsideLoopFinder final : public IssueFinder {
public:
    std::string name() const override { return kForeverInsideLoop; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            ForeverInsideLoopState state;
            for (const auto& e : collectEntities(target, ignoreLooseBlocks)) {
                visitForeverInsideLoopSeq(target, e.firstStmtId, state, e.rootId, out);
            }
        }
    }
};

} // namespace

void registerBugsPart1(FinderList& out) {
    out.push_back(std::make_unique<AmbiguousCustomBlockSignatureFinder>());
    out.push_back(std::make_unique<AmbiguousParameterNameUsedFinder>());
    out.push_back(std::make_unique<BlockingIfElseFinder>());
    out.push_back(std::make_unique<CallWithoutDefinitionFinder>());
    out.push_back(std::make_unique<ComparingLiteralsFinder>());
    out.push_back(std::make_unique<CustomBlockWithForeverFinder>());
    out.push_back(std::make_unique<CustomBlockWithTerminationFinder>());
    out.push_back(std::make_unique<EndlessRecursionFinder>());
    out.push_back(std::make_unique<ExpressionAsTouchingOrColorFinder>());
    out.push_back(std::make_unique<FloatingPointComparisonFinder>());
    out.push_back(std::make_unique<ForeverInsideIfFinder>());
    out.push_back(std::make_unique<ForeverInsideLoopFinder>());
}

} // namespace xyo::lint
