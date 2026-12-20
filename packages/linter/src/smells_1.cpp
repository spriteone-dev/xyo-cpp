#include "registry.hpp"
#include "xyo_lint/ast.hpp"
#include "xyo_lint/issue.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {
namespace {

// ---------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------

void appendToken(std::string& out, const std::string& s) {
    out += std::to_string(s.size());
    out += '#';
    out += s;
    out += ';';
}

bool isDependentMenuOpcode(const std::string& op) {
    static const std::unordered_set<std::string> menus = {
        "motion_goto_menu", "motion_glideto_menu", "motion_pointtowards_menu",
        "looks_costume", "looks_backdrops", "sound_sounds_menu",
        "control_create_clone_of_menu", "sensing_distancetomenu",
        "sensing_touchingobjectmenu", "sensing_keyoptions",
        "sensing_of_object_menu", "pen_menu_colorParam",
        "text2speech_menu_voices", "text2speech_menu_languages",
        "music_menu_DRUM", "note", "music_menu_INSTRUMENT",
        "translate_menu_languages", "videoSensing_menu_VIDEO_STATE",
        "videoSensing_menu_ATTRIBUTE", "videoSensing_menu_SUBJECT"
    };
    return menus.count(op) != 0;
}

bool isEventRootOpcode(const std::string& op) {
    static const std::unordered_set<std::string> events = {
        "event_whenflagclicked", "event_whenstageclicked",
        "event_whenthisspriteclicked", "event_whenbroadcastreceived",
        "event_whenbackdropswitchesto", "event_whengreaterthan",
        "event_whenkeypressed", "control_start_as_clone",
        // mBlock / extension event hats recognised by LitterBox
        "when_board_launch", "main", "when_board_shake",
        "when_board_tilt", "when_board_button", "when_volume_over",
        "when_brightness_less", "when_button_press",
        "videoSensing_whenMotionGreaterThan",
        "quantum_whenSuperpositionStart", "quantum_whenEntanglementStart",
        "quantum_whenMeasured"
    };
    if (events.count(op) != 0) return true;
    return isEventHat(op);
}

bool isIgnoredRootOpcode(const std::string& op) {
    if (op == "procedures_definition" || op == "procedures_prototype") return true;
    if (isDependentMenuOpcode(op)) return true;
    return false;
}

bool isLoopOpcodeForClone(const std::string& op) {
    return op == "control_forever" || op == "control_repeat" ||
           op == "control_repeat_until";
}

bool isIfOpcode(const std::string& op) {
    return op == "control_if" || op == "control_if_else";
}

bool isMovingOpcode(const std::string& op) {
    return op == "motion_changexby" || op == "motion_changeyby" ||
           op == "motion_glideto" || op == "motion_glidesecstoxy" ||
           op == "motion_goto" || op == "motion_gotoxy" ||
           op == "motion_movesteps" || op == "motion_setx" ||
           op == "motion_sety";
}

bool isTouchingOpcode(const std::string& op) {
    return op == "sensing_touchingobject" ||
           op == "sensing_coloristouchingcolor" ||
           op == "sensing_touchingcolor";
}

struct ScriptCandidate {
    std::string id;
    const Block* block = nullptr;
    bool loose = false;
    std::string stmtStart;
};

struct ProcCandidate {
    std::string id;        // procedures_definition block id
    std::string bodyStart;
    const ProcedureInfo* info = nullptr;
};

std::vector<ScriptCandidate> collectScriptCandidates(const Target& target) {
    std::vector<ScriptCandidate> out;
    std::unordered_set<std::string> seen;
    for (const auto& sid : target.scripts) {
        if (!seen.insert(sid).second) continue;
        const Block* b = target.getBlock(sid);
        if (!b) continue;
        if (isIgnoredRootOpcode(b->opcode)) continue;
        ScriptCandidate sc;
        sc.id = sid;
        sc.block = b;
        sc.loose = !isEventRootOpcode(b->opcode);
        sc.stmtStart = sc.loose ? sid : b->next;
        out.push_back(std::move(sc));
    }
    return out;
}

std::vector<ProcCandidate> collectProcCandidates(const Target& target) {
    std::vector<ProcCandidate> out;
    std::unordered_set<std::string> seen;
    for (const auto& pi : target.procedures) {
        if (!seen.insert(pi.defBlockId).second) continue;
        ProcCandidate pc;
        pc.id = pi.defBlockId;
        pc.info = &pi;
        const Block* def = target.getBlock(pi.defBlockId);
        if (def && !def->next.empty()) pc.bodyStart = def->next;
        else pc.bodyStart = pi.bodyFirstBlockId;
        out.push_back(std::move(pc));
    }
    // Fallback for programmatically built programs that did not fill `procedures`.
    if (out.empty()) {
        for (const auto& sid : target.scripts) {
            const Block* b = target.getBlock(sid);
            if (!b || b->opcode != "procedures_definition") continue;
            if (!seen.insert(sid).second) continue;
            ProcCandidate pc;
            pc.id = sid;
            pc.bodyStart = b->next;
            out.push_back(std::move(pc));
        }
    }
    return out;
}

void collectStatementIds(const Target& target, const std::string& startId,
                         std::vector<std::string>& out, int depth = 0) {
    if (startId.empty() || depth > 4096) return;
    std::unordered_set<std::string> visited;
    // Recursive helper via explicit stack is not necessary for typical project
    // sizes; use a local recursive lambda with a shared visited set.
    std::function<void(const std::string&, int)> rec = [&](const std::string& id, int d) {
        if (id.empty() || d > 4096 || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;
        if (!b->shadow) out.push_back(id);
        auto s1 = b->inputs.find("SUBSTACK");
        if (s1 != b->inputs.end() && !s1->second.blockId.empty()) {
            rec(s1->second.blockId, d + 1);
        }
        auto s2 = b->inputs.find("SUBSTACK2");
        if (s2 != b->inputs.end() && !s2->second.blockId.empty()) {
            rec(s2->second.blockId, d + 1);
        }
        if (!b->next.empty()) rec(b->next, d + 1);
    };
    rec(startId, depth);
}

std::vector<std::string> siblingChainIds(const Target& target, const std::string& startId) {
    std::vector<std::string> out;
    std::unordered_set<std::string> visited;
    std::string id = startId;
    while (!id.empty() && visited.insert(id).second) {
        const Block* b = target.getBlock(id);
        if (!b) break;
        if (!b->shadow) out.push_back(id);
        id = b->next;
    }
    return out;
}

std::string canonicalNumberToken(const std::string& raw) {
    if (raw.empty()) return "EMPTY";
    const char* p = raw.c_str();
    char* end = nullptr;
    double v = std::strtod(p, &end);
    if (end && end != p) {
        while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') ++end;
        if (*end == '\0' && std::isfinite(v)) {
            uint64_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%016llx",
                          static_cast<unsigned long long>(bits));
            return std::string("N") + buf;
        }
    }
    return "T" + raw;
}

// Signature cache for blocks / chains.  Mode 0 = exact, mode 1 = normalized
// (Type-2/3 clone detection), mode 2 = duplicate-sprite comparison (mostly
// exact but with procedure calls compared by argument order and argument
// reporter boolean/string variants treated alike).
class Canon {
public:
    explicit Canon(const Target& target) : target_(target) {}

    const std::string& block(const Block& b, int mode) {
        auto& cache = cacheFor(mode);
        if (b.id.empty()) {
            auto& ptrCache = ptrCacheFor(mode);
            auto it = ptrCache.find(&b);
            if (it != ptrCache.end()) return it->second;
            std::string sig = makeBlock(b, mode, 0);
            return ptrCache.emplace(&b, std::move(sig)).first->second;
        }
        auto it = cache.find(b.id);
        if (it != cache.end()) return it->second;
        std::string sig = makeBlock(b, mode, 0);
        auto res = cache.emplace(b.id, std::move(sig));
        return res.first->second;
    }

    std::string chain(const std::string& startId, int mode) {
        std::string out;
        std::unordered_set<std::string> visited;
        std::string id = startId;
        while (!id.empty() && visited.insert(id).second) {
            const Block* b = target_.getBlock(id);
            if (!b) break;
            appendToken(out, block(*b, mode));
            id = b->next;
        }
        return out;
    }

private:
    const Target& target_;
    std::unordered_map<std::string, std::string> rawCache_;
    std::unordered_map<std::string, std::string> normCache_;
    std::unordered_map<std::string, std::string> dupCache_;
    std::unordered_map<const Block*, std::string> rawPtrCache_;
    std::unordered_map<const Block*, std::string> normPtrCache_;
    std::unordered_map<const Block*, std::string> dupPtrCache_;

    std::unordered_map<std::string, std::string>& cacheFor(int mode) {
        if (mode == 1) return normCache_;
        if (mode == 2) return dupCache_;
        return rawCache_;
    }

    std::unordered_map<const Block*, std::string>& ptrCacheFor(int mode) {
        if (mode == 1) return normPtrCache_;
        if (mode == 2) return dupPtrCache_;
        return rawPtrCache_;
    }

    static std::string literalToken(const Input& in, int mode) {
        int t = in.literalType;
        const std::string& v = in.literalValue;
        if (mode == 1) {
            if (t >= 4 && t <= 8) return "NUM";
            if (t == 9) return "COL:" + v;
            if (t == 10 || t == 11) return "STR";
            if (t == 12) return "VAR";
            if (t == 13) return "LIST";
            return "LIT" + std::to_string(t);
        }
        if (t >= 4 && t <= 8) return "NUM:" + canonicalNumberToken(v);
        if (t == 9) return "COL:" + v;
        if (t == 10 || t == 11) return "STR:" + v;
        if (t == 12) return "VAR:" + v;
        if (t == 13) return "LIST:" + v;
        return "LIT" + std::to_string(t) + ":" + v;
    }

    std::string inputValue(const Input& in, int mode, int depth) {
        if (!in.blockId.empty()) {
            const Block* child = target_.getBlock(in.blockId);
            if (child) return makeBlock(*child, mode, depth + 1);
            return "MISSING";
        }
        if (in.isLiteral) return literalToken(in, mode);
        return "EMPTY";
    }

    std::string makeBlock(const Block& b, int mode, int depth) {
        if (depth > 256) return "DEEP";
        const std::string& op = b.opcode;

        if (op == "math_number") {
            std::string val = getFieldValue(b, "NUM");
            if (mode == 1) return "NUM";
            return "NUM:" + canonicalNumberToken(val);
        }
        if (op == "text") {
            std::string val = getFieldValue(b, "TEXT");
            if (mode == 1) return "STR";
            return "STR:" + val;
        }
        if (op == "colour_picker") {
            std::string val = getFieldValue(b, "COLOUR");
            return "COL:" + val;
        }

        std::string out;
        if (mode != 0 &&
            (op == "argument_reporter_boolean" ||
             op == "argument_reporter_string_number")) {
            appendToken(out, "argument_reporter_param");
        } else {
            appendToken(out, op);
        }

        // Fields (std::map is already sorted by name).
        for (const auto& kv : b.fields) {
            const std::string& key = kv.first;
            appendToken(out, key);
            if (key == "VARIABLE") {
                appendToken(out, mode == 0 ? ("FVAR:" + kv.second.value) : "FVAR");
            } else if (key == "LIST") {
                appendToken(out, mode == 0 ? ("FLIST:" + kv.second.value) : "FLIST");
            } else if (isArgumentReporterOpcode(op) && key == "VALUE") {
                appendToken(out, mode == 0 ? ("FPARAM:" + kv.second.value) : "FPARAM");
            } else if (mode == 1 && isPositionOrTouchMenu(op)) {
                appendToken(out, normalizedMenuField(op, kv.second.value));
            } else {
                appendToken(out, "FVAL:" + kv.second.value);
            }
        }

        // Inputs.
        if (op == "procedures_call" && b.hasMutation &&
            !b.mutation.argumentIds.empty()) {
            std::unordered_set<std::string> emitted;
            for (const auto& argId : b.mutation.argumentIds) {
                emitted.insert(argId);
                auto it = b.inputs.find(argId);
                if (it == b.inputs.end()) {
                    appendToken(out, "EMPTY");
                } else {
                    appendToken(out, inputValue(it->second, mode, depth));
                }
            }
            for (const auto& kv : b.inputs) {
                if (emitted.insert(kv.first).second) {
                    appendToken(out, inputValue(kv.second, mode, depth));
                }
            }
        } else {
            for (const auto& kv : b.inputs) {
                const std::string& key = kv.first;
                const Input& in = kv.second;
                appendToken(out, key);
                if (key == "SUBSTACK" || key == "SUBSTACK2") {
                    if (!in.blockId.empty()) {
                        appendToken(out, chain(in.blockId, mode));
                    } else {
                        appendToken(out, "EMPTY");
                    }
                } else {
                    appendToken(out, inputValue(in, mode, depth));
                }
            }
        }

        if (b.hasMutation || !b.mutation.proccode.empty()) {
            appendToken(out, "M:" + b.mutation.proccode);
        }
        return out;
    }

    static bool isArgumentReporterOpcode(const std::string& op) {
        return op == "argument_reporter_boolean" ||
               op == "argument_reporter_string_number";
    }

    static bool isPositionOrTouchMenu(const std::string& op) {
        return op == "sensing_touchingobjectmenu" ||
               op == "motion_goto_menu" ||
               op == "motion_glideto_menu" ||
               op == "motion_pointtowards_menu" ||
               op == "sensing_distancetomenu";
    }

    static std::string normalizedMenuField(const std::string& op,
                                            const std::string& value) {
        if (op == "sensing_touchingobjectmenu") {
            if (value == "_mouse_") return "MOUSE";
            if (value == "_edge_") return "EDGE";
            return "MENUSTR";
        }
        if (value == "_mouse_") return "MOUSE";
        if (value == "_random_") return "RANDOM";
        return "MENUSTR";
    }
};

struct CloneBlockInfo {
    std::vector<std::pair<int, int>> positions;

    int size() const { return static_cast<int>(positions.size()); }
    int firstX() const { return positions.front().first; }
    int firstY() const { return positions.front().second; }
    int lastX() const { return positions.back().first; }
    int lastY() const { return positions.back().second; }

    bool hasOverlap() const {
        std::unordered_set<int> xs;
        for (const auto& p : positions) xs.insert(p.first);
        for (const auto& p : positions) {
            if (xs.count(p.second) != 0) return true;
        }
        return false;
    }

    bool overlaps(const CloneBlockInfo& other, bool selfComparison) const {
        auto overlapsList = [](const std::vector<std::pair<int, int>>& a,
                               bool useSecond,
                               const std::vector<std::pair<int, int>>& b) {
            std::unordered_set<int> vals;
            for (const auto& p : a) vals.insert(useSecond ? p.second : p.first);
            for (const auto& p : b) {
                if (vals.count(useSecond ? p.second : p.first) != 0) return true;
            }
            return false;
        };
        if (selfComparison) {
            return overlapsList(positions, false, other.positions) ||
                   overlapsList(positions, true, other.positions);
        }
        return overlapsList(positions, false, other.positions) &&
               overlapsList(positions, true, other.positions);
    }

    bool extendsWithGap(const CloneBlockInfo& other, int gapSize) const {
        int diffX = firstX() - other.lastX() - 1;
        if (diffX < 0 || diffX > gapSize) return false;
        int diffY = firstY() - other.lastY() - 1;
        return diffY >= 0 && std::abs(diffY) <= gapSize;
    }
};

struct CodeCloneResult {
    std::vector<std::pair<int, int>> positions;
    int size() const { return static_cast<int>(positions.size()); }
};

bool cloneSubsumes(const CodeCloneResult& current, const CodeCloneResult& other,
                   const std::vector<std::string>& stmts1,
                   const std::vector<std::string>& stmts2) {
    std::unordered_set<std::string> firstIds;
    std::unordered_set<std::string> secondIds;
    for (const auto& p : other.positions) {
        if (p.first >= 0 && p.first < static_cast<int>(stmts1.size()))
            firstIds.insert(stmts1[p.first]);
        if (p.second >= 0 && p.second < static_cast<int>(stmts2.size()))
            secondIds.insert(stmts2[p.second]);
    }
    for (const auto& p : current.positions) {
        if (p.first >= 0 && p.first < static_cast<int>(stmts1.size()))
            firstIds.erase(stmts1[p.first]);
        if (p.second >= 0 && p.second < static_cast<int>(stmts2.size()))
            secondIds.erase(stmts2[p.second]);
    }
    return firstIds.empty() && secondIds.empty();
}

void insertCloneResult(std::vector<CodeCloneResult>& clones, CodeCloneResult clone,
                       const std::vector<std::string>& stmts1,
                       const std::vector<std::string>& stmts2) {
    for (auto it = clones.begin(); it != clones.end();) {
        if (cloneSubsumes(*it, clone, stmts1, stmts2)) return;
        if (cloneSubsumes(clone, *it, stmts1, stmts2)) {
            it = clones.erase(it);
        } else {
            ++it;
        }
    }
    clones.push_back(std::move(clone));
}

std::vector<CloneBlockInfo> getAllBlocks(const std::vector<bool>& matrix,
                                         int width, int height, int minSize,
                                         bool selfComparison) {
    std::vector<CloneBlockInfo> blocks;
    if (width == 0 || height == 0) return blocks;
    std::vector<bool> covered(static_cast<size_t>(width) * height, false);

    for (int i = 0; i < width; ++i) {
        for (int j = 0; j < height; ++j) {
            if (covered[static_cast<size_t>(i) * height + j]) continue;
            CloneBlockInfo block;
            int x = i;
            int y = j;
            while (x < width && y < height &&
                   matrix[static_cast<size_t>(x) * height + y]) {
                block.positions.emplace_back(x, y);
                ++x;
                ++y;
            }
            if (block.size() < minSize) continue;
            if (selfComparison && block.hasOverlap()) continue;
            bool overlapsExisting = false;
            for (const auto& other : blocks) {
                if (other.size() != width && other.overlaps(block, selfComparison)) {
                    overlapsExisting = true;
                    break;
                }
            }
            if (overlapsExisting) continue;
            for (const auto& p : block.positions) {
                covered[static_cast<size_t>(p.first) * height + p.second] = true;
            }
            blocks.push_back(std::move(block));
        }
    }
    return blocks;
}

struct StatementRoot {
    std::string id;
    bool isProcedure = false;
    std::vector<std::string> stmts;
    std::vector<std::string> rawSigs;
    std::vector<std::string> normSigs;
};

StatementRoot buildStatementRoot(const Target& target, const std::string& id,
                                 bool isProc, const std::string& start,
                                 Canon& canon) {
    StatementRoot root;
    root.id = id;
    root.isProcedure = isProc;
    collectStatementIds(target, start, root.stmts);
    root.rawSigs.reserve(root.stmts.size());
    root.normSigs.reserve(root.stmts.size());
    for (const auto& sid : root.stmts) {
        const Block* b = target.getBlock(sid);
        if (!b) {
            root.rawSigs.emplace_back();
            root.normSigs.emplace_back();
            continue;
        }
        root.rawSigs.push_back(canon.block(*b, 0));
        root.normSigs.push_back(canon.block(*b, 1));
    }
    return root;
}

void runCloneCheck(const Target& target, const StatementRoot& r1,
                   const StatementRoot& r2, int cloneType,
                   std::vector<CodeCloneResult>& out) {
    int width = static_cast<int>(r1.stmts.size());
    int height = static_cast<int>(r2.stmts.size());
    if (width == 0 || height == 0) return;
    bool selfComparison = (r1.id == r2.id);

    std::vector<bool> matrix(static_cast<size_t>(width) * height, false);
    for (int i = 0; i < width; ++i) {
        int start = selfComparison ? i : 0;
        for (int j = start; j < height; ++j) {
            matrix[static_cast<size_t>(i) * height + j] =
                (r1.normSigs[i] == r2.normSigs[j]);
        }
    }

    auto rawEqual = [&](const CodeCloneResult& clone) {
        for (const auto& p : clone.positions) {
            if (r1.rawSigs[p.first] != r2.rawSigs[p.second]) return false;
        }
        return true;
    };

    std::vector<CodeCloneResult> results;
    if (cloneType == 3) {
        auto blocks = getAllBlocks(matrix, width, height, 1, selfComparison);
        for (size_t i = 0; i + 1 < blocks.size(); ++i) {
            const CloneBlockInfo& block = blocks[i];
            for (size_t j = i + 1; j < blocks.size(); ++j) {
                const CloneBlockInfo& other = blocks[j];
                if (other.size() < 1) continue;
                if (block.size() + other.size() < 6) continue;
                if (!other.extendsWithGap(block, 2)) continue;
                CodeCloneResult clone;
                clone.positions = block.positions;
                clone.positions.insert(clone.positions.end(),
                                       other.positions.begin(), other.positions.end());
                if (clone.size() >= 6) {
                    insertCloneResult(results, std::move(clone), r1.stmts, r2.stmts);
                }
            }
        }
    } else {
        auto blocks = getAllBlocks(matrix, width, height, 6, selfComparison);
        for (const auto& block : blocks) {
            if (selfComparison && block.size() == width) continue;
            CodeCloneResult clone;
            clone.positions = block.positions;
            bool same = rawEqual(clone);
            if ((cloneType == 1 && !same) || (cloneType == 2 && same)) continue;
            insertCloneResult(results, std::move(clone), r1.stmts, r2.stmts);
        }
    }
    out.insert(out.end(), results.begin(), results.end());
    (void)target;
}

void emitCloneIssues(const Target& target, const StatementRoot& r1,
                     const StatementRoot& r2,
                     const std::vector<CodeCloneResult>& clones,
                     const std::string& finderName, const std::string& actorName,
                     std::set<std::string>& emittedKeys,
                     std::vector<Issue>& out) {
    for (const auto& clone : clones) {
        if (clone.positions.empty()) continue;
        auto emitOne = [&](const StatementRoot& root, int stmtIndex,
                           int mode) {
            if (stmtIndex < 0 ||
                stmtIndex >= static_cast<int>(root.stmts.size())) {
                return;
            }
            const std::string& blockId = root.stmts[stmtIndex];
            std::string nodeSig;
            for (const auto& p : clone.positions) {
                int idx = (mode == 0) ? p.first : p.second;
                if (idx >= 0 && idx < static_cast<int>(root.rawSigs.size())) {
                    appendToken(nodeSig, root.rawSigs[idx]);
                }
            }
            std::string key = actorName + "|" + finderName + "|" + root.id +
                              "|" + blockId + "|" + nodeSig;
            if (!emittedKeys.insert(key).second) return;
            Issue iss;
            iss.finderName = finderName;
            iss.type = IssueType::Smell;
            iss.severity = IssueSeverity::Medium;
            iss.actorName = actorName;
            iss.scriptId = root.id;
            iss.blockId = blockId;
            iss.hint = finderName;
            out.push_back(std::move(iss));
        };
        emitOne(r1, clone.positions.front().first, 0);
        emitOne(r2, clone.positions.front().second, 1);
    }
    (void)target;
}

// ---------------------------------------------------------------------------
// 1. AmbiguousParameterNameUnused
// ---------------------------------------------------------------------------

class AmbiguousParameterNameUnusedFinder : public IssueFinder {
public:
    std::string name() const override { return "ambiguous_parameter_name_unused"; }
    IssueType issueType() const override { return IssueType::Smell; }

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            auto procs = collectProcCandidates(target);
            for (const auto& pc : procs) {
                if (!pc.info) continue;
                const auto& argNames = pc.info->argNames;
                std::vector<std::string> ambiguousNames;
                for (size_t i = 0; i < argNames.size(); ++i) {
                    for (size_t j = i + 1; j < argNames.size(); ++j) {
                        if (argNames[i] == argNames[j]) {
                            if (std::find(ambiguousNames.begin(),
                                          ambiguousNames.end(),
                                          argNames[i]) == ambiguousNames.end()) {
                                ambiguousNames.push_back(argNames[i]);
                            }
                        }
                    }
                }
                if (ambiguousNames.empty()) continue;

                bool used = false;
                auto checkName = [&](const std::string& n) {
                    if (used) return;
                    if (std::find(ambiguousNames.begin(), ambiguousNames.end(),
                                  n) != ambiguousNames.end()) {
                        used = true;
                    }
                };

                if (!pc.bodyStart.empty()) {
                    walkScript(target, pc.bodyStart, [&](const Block& b) {
                        if (used) return;
                        // Parameter reporter references
                        if (b.opcode == "argument_reporter_boolean" ||
                            b.opcode == "argument_reporter_string_number") {
                            checkName(getFieldValue(b, "VALUE"));
                        }
                        checkName(getFieldValue(b, "VARIABLE"));
                        checkName(getFieldValue(b, "LIST"));
                        for (const auto& kv : b.inputs) {
                            const Input& in = kv.second;
                            if (in.isLiteral &&
                                (in.literalType == 12 || in.literalType == 13)) {
                                checkName(in.literalValue);
                            }
                        }
                    });
                }

                if (!used) {
                    Issue iss;
                    iss.finderName = name();
                    iss.type = issueType();
                    iss.severity = IssueSeverity::Medium;
                    iss.actorName = target.name;
                    iss.scriptId = pc.id;
                    iss.blockId = pc.id;
                    iss.hint = name();
                    out.push_back(std::move(iss));
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 2. BusyWaiting
// ---------------------------------------------------------------------------

bool blockHasStop(const Target& target, const std::string& startId,
                  std::string& lastHint) {
    bool found = false;
    if (startId.empty()) return false;
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        std::string cur = id;
        while (!cur.empty() && visited.insert(cur).second) {
            const Block* b = target.getBlock(cur);
            if (!b) break;
            if (b->opcode == "control_stop") {
                std::string opt = getFieldValue(*b, "STOP_OPTION");
                if (opt == "all") {
                    found = true;
                    lastHint = "busy_waiting_all";
                } else if (opt == "this script") {
                    found = true;
                    lastHint = "busy_waiting_script";
                }
            } else if (b->opcode == "control_delete_this_clone") {
                found = true;
                lastHint = "busy_waiting_clone";
            }
            auto s1 = b->inputs.find("SUBSTACK");
            if (s1 != b->inputs.end() && !s1->second.blockId.empty()) {
                rec(s1->second.blockId);
            }
            auto s2 = b->inputs.find("SUBSTACK2");
            if (s2 != b->inputs.end() && !s2->second.blockId.empty()) {
                rec(s2->second.blockId);
            }
            cur = b->next;
        }
    };
    rec(startId);
    return found;
}

class BusyWaitingFinder : public IssueFinder {
public:
    std::string name() const override { return "busy_waiting"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            auto scripts = collectScriptCandidates(target);
            for (const auto& sc : scripts) {
                if (ignoreLooseBlocks && sc.loose) continue;
                if (!sc.block) continue;
                walkStatements(target, sc.stmtStart, [&](const Block& b) {
                    if (b.opcode != "control_forever") return;
                    auto sub = b.inputs.find("SUBSTACK");
                    if (sub == b.inputs.end() || sub->second.blockId.empty()) return;
                    auto body = siblingChainIds(target, sub->second.blockId);
                    if (body.size() != 1) return;
                    const Block* only = target.getBlock(body[0]);
                    if (!only || only->opcode != "control_if") return;
                    auto thenInput = only->inputs.find("SUBSTACK");
                    if (thenInput == only->inputs.end() ||
                        thenInput->second.blockId.empty()) {
                        return;
                    }
                    std::string hint;
                    if (blockHasStop(target, thenInput->second.blockId, hint)) {
                        Issue iss;
                        iss.finderName = name();
                        iss.type = issueType();
                        iss.severity = defaultSeverity();
                        iss.actorName = target.name;
                        iss.scriptId = sc.id;
                        iss.blockId = only->id;
                        iss.hint = hint;
                        out.push_back(std::move(iss));
                    }
                });
            }
            auto procs = collectProcCandidates(target);
            for (const auto& pc : procs) {
                walkStatements(target, pc.bodyStart, [&](const Block& b) {
                    if (b.opcode != "control_forever") return;
                    auto sub = b.inputs.find("SUBSTACK");
                    if (sub == b.inputs.end() || sub->second.blockId.empty()) return;
                    auto body = siblingChainIds(target, sub->second.blockId);
                    if (body.size() != 1) return;
                    const Block* only = target.getBlock(body[0]);
                    if (!only || only->opcode != "control_if") return;
                    auto thenInput = only->inputs.find("SUBSTACK");
                    if (thenInput == only->inputs.end() ||
                        thenInput->second.blockId.empty()) {
                        return;
                    }
                    std::string hint;
                    if (blockHasStop(target, thenInput->second.blockId, hint)) {
                        Issue iss;
                        iss.finderName = name();
                        iss.type = issueType();
                        iss.severity = defaultSeverity();
                        iss.actorName = target.name;
                        iss.scriptId = pc.id;
                        iss.blockId = only->id;
                        iss.hint = hint;
                        out.push_back(std::move(iss));
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 3-6. ClonedCodeType1 / Type2 / Type3
// ---------------------------------------------------------------------------

class ClonedCodeFinder : public IssueFinder {
public:
    ClonedCodeFinder(int cloneType, std::string finderName)
        : cloneType_(cloneType), finderName_(std::move(finderName)) {}

    std::string name() const override { return finderName_; }
    IssueType issueType() const override { return IssueType::Smell; }

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            Canon canon(target);
            auto scripts = collectScriptCandidates(target);
            if (ignoreLooseBlocks) {
                scripts.erase(
                    std::remove_if(scripts.begin(), scripts.end(),
                                   [](const ScriptCandidate& s) { return s.loose; }),
                    scripts.end());
            }
            auto procs = collectProcCandidates(target);

            std::vector<StatementRoot> scriptRoots;
            scriptRoots.reserve(scripts.size());
            for (const auto& sc : scripts) {
                scriptRoots.push_back(buildStatementRoot(
                    target, sc.id, false, sc.stmtStart, canon));
            }
            std::vector<StatementRoot> procRoots;
            procRoots.reserve(procs.size());
            for (const auto& pc : procs) {
                procRoots.push_back(buildStatementRoot(
                    target, pc.id, true, pc.bodyStart, canon));
            }

            std::set<std::string> emittedKeys;

            for (size_t i = 0; i < scriptRoots.size(); ++i) {
                for (size_t j = i; j < scriptRoots.size(); ++j) {
                    std::vector<CodeCloneResult> clones;
                    runCloneCheck(target, scriptRoots[i], scriptRoots[j],
                                  cloneType_, clones);
                    emitCloneIssues(target, scriptRoots[i], scriptRoots[j],
                                    clones, finderName_, target.name,
                                    emittedKeys, out);
                }
                for (const auto& procRoot : procRoots) {
                    std::vector<CodeCloneResult> clones;
                    runCloneCheck(target, scriptRoots[i], procRoot,
                                  cloneType_, clones);
                    emitCloneIssues(target, scriptRoots[i], procRoot, clones,
                                    finderName_, target.name, emittedKeys, out);
                }
            }
            for (size_t i = 0; i < procRoots.size(); ++i) {
                for (size_t j = i; j < procRoots.size(); ++j) {
                    std::vector<CodeCloneResult> clones;
                    runCloneCheck(target, procRoots[i], procRoots[j],
                                  cloneType_, clones);
                    emitCloneIssues(target, procRoots[i], procRoots[j], clones,
                                    finderName_, target.name, emittedKeys, out);
                }
            }
        }
    }

private:
    int cloneType_;
    std::string finderName_;
};

// ---------------------------------------------------------------------------
// 7. DeadCode
// ---------------------------------------------------------------------------

class DeadCodeFinder : public IssueFinder {
public:
    std::string name() const override { return "dead_code"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            auto scripts = collectScriptCandidates(target);
            for (const auto& sc : scripts) {
                if (!sc.loose || !sc.block) continue;
                if (sc.stmtStart.empty()) continue;
                const Block* top = target.getBlock(sc.stmtStart);
                if (!top) continue;
                Issue iss;
                iss.finderName = name();
                iss.type = issueType();
                iss.severity = defaultSeverity();
                iss.actorName = target.name;
                iss.scriptId = sc.id;
                iss.blockId = top->id;
                iss.hint = name();
                out.push_back(std::move(iss));
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 8. DeleteCloneInLoop
// ---------------------------------------------------------------------------

class DeleteCloneInLoopFinder : public IssueFinder {
public:
    std::string name() const override { return "delete_clone_in_loop"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            auto scripts = collectScriptCandidates(target);
            for (const auto& sc : scripts) {
                if (sc.loose || !sc.block) continue;
                if (sc.block->opcode != "control_start_as_clone") continue;
                if (sc.stmtStart.empty()) continue;
                bool insideLoop = false;
                bool insideIf = false;
                emitForChain(target, sc.stmtStart, sc.id, target.name,
                             insideLoop, insideIf, out);
            }
        }
    }

private:
    void emitForChain(const Target& target, const std::string& startId,
                      const std::string& scriptId, const std::string& actorName,
                      bool& insideLoop, bool& insideIf,
                      std::vector<Issue>& out) const {
        std::unordered_set<std::string> visited;
        std::string cur = startId;
        while (!cur.empty() && visited.insert(cur).second) {
            const Block* b = target.getBlock(cur);
            if (!b) break;
            const std::string& op = b->opcode;
            if (isLoopOpcodeForClone(op)) {
                insideLoop = true;
                visitChildren(target, *b, scriptId, actorName,
                              insideLoop, insideIf, out);
                insideLoop = false;
            } else if (isIfOpcode(op)) {
                insideIf = true;
                visitChildren(target, *b, scriptId, actorName,
                              insideLoop, insideIf, out);
                insideIf = false;
            } else if (op == "control_delete_this_clone") {
                if (insideLoop && !insideIf) {
                    Issue iss;
                    iss.finderName = name();
                    iss.type = issueType();
                    iss.severity = defaultSeverity();
                    iss.actorName = actorName;
                    iss.scriptId = scriptId;
                    iss.blockId = b->id;
                    iss.hint = name();
                    out.push_back(std::move(iss));
                }
                visitChildren(target, *b, scriptId, actorName,
                              insideLoop, insideIf, out);
            } else {
                visitChildren(target, *b, scriptId, actorName,
                              insideLoop, insideIf, out);
            }
            cur = b->next;
        }
    }

    void visitChildren(const Target& target, const Block& b,
                       const std::string& scriptId, const std::string& actorName,
                       bool& insideLoop, bool& insideIf,
                       std::vector<Issue>& out) const {
        auto s1 = b.inputs.find("SUBSTACK");
        if (s1 != b.inputs.end() && !s1->second.blockId.empty()) {
            emitForChain(target, s1->second.blockId, scriptId, actorName,
                         insideLoop, insideIf, out);
        }
        auto s2 = b.inputs.find("SUBSTACK2");
        if (s2 != b.inputs.end() && !s2->second.blockId.empty()) {
            emitForChain(target, s2->second.blockId, scriptId, actorName,
                         insideLoop, insideIf, out);
        }
    }
};

// ---------------------------------------------------------------------------
// 9. DoubleIf
// ---------------------------------------------------------------------------

bool subtreeHasMovingBlock(const Target& target, const std::string& startId) {
    if (startId.empty()) return false;
    bool found = false;
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        std::string cur = id;
        while (!cur.empty() && visited.insert(cur).second) {
            const Block* b = target.getBlock(cur);
            if (!b) break;
            if (isMovingOpcode(b->opcode)) {
                found = true;
                return;
            }
            auto s1 = b->inputs.find("SUBSTACK");
            if (s1 != b->inputs.end() && !s1->second.blockId.empty()) {
                rec(s1->second.blockId);
            }
            auto s2 = b->inputs.find("SUBSTACK2");
            if (s2 != b->inputs.end() && !s2->second.blockId.empty()) {
                rec(s2->second.blockId);
            }
            if (found) return;
            cur = b->next;
        }
    };
    rec(startId);
    return found;
}

class DoubleIfFinder : public IssueFinder {
public:
    std::string name() const override { return "double_if"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            Canon canon(target);
            auto scripts = collectScriptCandidates(target);
            for (const auto& sc : scripts) {
                if (ignoreLooseBlocks && sc.loose) continue;
                if (sc.stmtStart.empty()) continue;
                std::unordered_set<std::string> processed;
                processStmtList(target, canon, sc.id, sc.stmtStart,
                                target.name, processed, out);
            }
            auto procs = collectProcCandidates(target);
            for (const auto& pc : procs) {
                if (pc.bodyStart.empty()) continue;
                std::unordered_set<std::string> processed;
                processStmtList(target, canon, pc.id, pc.bodyStart,
                                target.name, processed, out);
            }
        }
    }

private:
    void processStmtList(const Target& target, Canon& canon,
                         const std::string& contextId, const std::string& startId,
                         const std::string& actorName,
                         std::unordered_set<std::string>& processed,
                         std::vector<Issue>& out) const {
        if (startId.empty() || !processed.insert(startId).second) return;
        auto ids = siblingChainIds(target, startId);
        const Block* lastIf = nullptr;
        const Block* lastCond = nullptr;
        bool moved = subtreeHasMovingBlock(target, startId);

        for (const auto& id : ids) {
            const Block* b = target.getBlock(id);
            if (!b) continue;
            if (isIfOpcode(b->opcode)) {
                const Block* cond = getInputBlock(target, *b, "CONDITION");
                if (lastIf != nullptr) {
                    bool condEqual = false;
                    if (lastCond == nullptr && cond == nullptr) {
                        condEqual = true;
                    } else if (lastCond && cond) {
                        condEqual = canon.block(*lastCond, 0) ==
                                    canon.block(*cond, 0);
                    }
                    bool touching = cond && isTouchingOpcode(cond->opcode);
                    if (condEqual && !(moved && touching)) {
                        Issue iss;
                        iss.finderName = name();
                        iss.type = issueType();
                        iss.severity = defaultSeverity();
                        iss.actorName = actorName;
                        iss.scriptId = contextId;
                        iss.blockId = b->id;
                        iss.hint = name();
                        out.push_back(std::move(iss));
                    }
                }
                lastIf = b;
                lastCond = cond;
            } else {
                lastIf = nullptr;
                lastCond = nullptr;
            }
        }

        for (const auto& id : ids) {
            const Block* b = target.getBlock(id);
            if (!b) continue;
            for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
                auto it = b->inputs.find(key);
                if (it != b->inputs.end() && !it->second.blockId.empty()) {
                    processStmtList(target, canon, contextId,
                                    it->second.blockId, actorName,
                                    processed, out);
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 10. DuplicateSprite
// ---------------------------------------------------------------------------

std::string variableTypeFromInitial(const std::string& v) {
    if (v == "true" || v == "false") return "bool";
    if (!v.empty()) {
        char* end = nullptr;
        double d = std::strtod(v.c_str(), &end);
        if (end && *end == '\0' && std::isfinite(d)) return "num";
    }
    return "str";
}

struct DeclarationSummary {
    std::vector<std::string> vars;    // name + type
    std::vector<std::string> lists;   // name
    std::vector<std::string> bcasts;  // name
};

DeclarationSummary summarizeDeclarations(const Target& t) {
    DeclarationSummary s;
    for (const auto& kv : t.variables) {
        s.vars.push_back(kv.second.name + "\x1f" +
                         variableTypeFromInitial(kv.second.initialValue));
    }
    for (const auto& kv : t.lists) {
        s.lists.push_back(kv.second.name);
    }
    for (const auto& kv : t.broadcasts) {
        s.bcasts.push_back(kv.second);
    }
    std::sort(s.vars.begin(), s.vars.end());
    std::sort(s.lists.begin(), s.lists.end());
    std::sort(s.bcasts.begin(), s.bcasts.end());
    return s;
}

bool declarationsEqual(const Target& a, const Target& b) {
    auto da = summarizeDeclarations(a);
    auto db = summarizeDeclarations(b);
    return da.vars == db.vars && da.lists == db.lists &&
           da.bcasts == db.bcasts;
}

std::string procedureParamType(const Target& target, const ProcedureInfo& pi,
                               size_t idx) {
    const Block* proto = target.getBlock(pi.protoBlockId);
    if (proto) {
        if (idx < pi.argIds.size()) {
            const Block* reporter = getInputBlock(target, *proto, pi.argIds[idx]);
            if (reporter) {
                if (reporter->opcode == "argument_reporter_boolean") return "bool";
                if (reporter->opcode == "argument_reporter_string_number") return "str";
            }
        }
    }
    if (idx < pi.argDefaults.size()) {
        const std::string& d = pi.argDefaults[idx];
        if (d == "false" || d == "true") return "bool";
    }
    return "str";
}

bool procedureParametersEqual(const Target& a, const ProcedureInfo& pa,
                              const Target& b, const ProcedureInfo& pb) {
    if (pa.argNames.size() != pb.argNames.size()) return false;
    for (size_t i = 0; i < pa.argNames.size(); ++i) {
        if (pa.argNames[i] != pb.argNames[i]) return false;
        if (procedureParamType(a, pa, i) != procedureParamType(b, pb, i))
            return false;
    }
    return true;
}

bool compareScriptNodes(const Block& ba, const Block& bb,
                        Canon& ca, Canon& cb) {
    return ca.block(ba, 2) == cb.block(bb, 2);
}

bool compareScriptOutline(const Target& a, const std::string& startA,
                          const Target& b, const std::string& startB,
                          Canon& ca, Canon& cb) {
    auto sa = siblingChainIds(a, startA);
    auto sb = siblingChainIds(b, startB);
    if (sa.size() != sb.size()) return false;
    for (size_t i = 0; i < sa.size(); ++i) {
        const Block* ba = a.getBlock(sa[i]);
        const Block* bb = b.getBlock(sb[i]);
        if (!ba || !bb) return false;
        if (!compareScriptNodes(*ba, *bb, ca, cb)) return false;
    }
    return true;
}

bool compareScriptLists(const Target& a, const Target& b) {
    Canon ca(a), cb(b);
    auto sa = collectScriptCandidates(a);
    auto sb = collectScriptCandidates(b);
    if (sa.size() != sb.size()) return false;
    std::vector<bool> used(sb.size(), false);
    for (const auto& xa : sa) {
        bool found = false;
        for (size_t j = 0; j < sb.size(); ++j) {
            if (used[j]) continue;
            if (!compareScriptOutline(a, xa.stmtStart, b, sb[j].stmtStart,
                                      ca, cb)) {
                continue;
            }
            used[j] = true;
            found = true;
            break;
        }
        if (!found) return false;
    }
    return true;
}

bool compareProcedureLists(const Target& a, const Target& b) {
    auto pa = collectProcCandidates(a);
    auto pb = collectProcCandidates(b);
    if (pa.size() != pb.size()) return false;
    Canon ca(a), cb(b);
    for (const auto& xa : pa) {
        bool found = false;
        for (const auto& xb : pb) {
            if (!xa.info || !xb.info) {
                if (xa.info || xb.info) continue;
            } else if (!procedureParametersEqual(a, *xa.info, b, *xb.info)) {
                continue;
            }
            if (ca.chain(xa.bodyStart, 2) != cb.chain(xb.bodyStart, 2)) continue;
            found = true;
            break;
        }
        if (!found) return false;
    }
    return true;
}

bool areActorsIdenticalForDuplicateSprite(const Target& a, const Target& b) {
    if (a.isStage != b.isStage) return false;
    if (!compareScriptLists(a, b)) return false;
    if (!compareProcedureLists(a, b)) return false;
    if (!declarationsEqual(a, b)) return false;
    return true;
}

class DuplicateSpriteFinder : public IssueFinder {
public:
    std::string name() const override { return "duplicate_sprite"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        std::vector<const Target*> queue;
        for (const auto& t : program.targets) queue.push_back(&t);

        size_t idx = 0;
        // Mimic LitterBox Queue: actors are popped in order; when an identical
        // other actor is found it is removed from the remaining queue and one
        // issue is emitted for the currently popped actor.
        std::vector<const Target*> remaining = queue;
        while (!remaining.empty()) {
            const Target* actor = remaining.front();
            remaining.erase(remaining.begin());
            auto actorScripts = collectScriptCandidates(*actor);
            auto actorProcs = collectProcCandidates(*actor);
            if (actorScripts.empty() && actorProcs.empty()) continue;

            for (auto it = remaining.begin(); it != remaining.end();) {
                const Target* other = *it;
                if (areActorsIdenticalForDuplicateSprite(*actor, *other)) {
                    Issue iss;
                    iss.finderName = name();
                    iss.type = issueType();
                    iss.severity = defaultSeverity();
                    iss.actorName = actor->name;
                    iss.hint = name();
                    out.push_back(std::move(iss));
                    it = remaining.erase(it);
                } else {
                    ++it;
                }
            }
            ++idx;
        }
        (void)idx;
    }
};

// ---------------------------------------------------------------------------
// 11. DuplicatedScript
// ---------------------------------------------------------------------------

std::string scriptIdentity(const Target& /*target*/, const ScriptCandidate& sc,
                           Canon& canon) {
    std::string sig;
    if (sc.loose) {
        appendToken(sig, "N");
        appendToken(sig, canon.chain(sc.stmtStart, 0));
    } else if (sc.block) {
        appendToken(sig, "E");
        appendToken(sig, canon.block(*sc.block, 0));
        appendToken(sig, canon.chain(sc.stmtStart, 0));
    } else {
        appendToken(sig, "?");
    }
    return sig;
}

class DuplicatedScriptFinder : public IssueFinder {
public:
    std::string name() const override { return "duplicated_script"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            Canon canon(target);
            auto scripts = collectScriptCandidates(target);
            if (ignoreLooseBlocks) {
                scripts.erase(
                    std::remove_if(scripts.begin(), scripts.end(),
                                   [](const ScriptCandidate& s) { return s.loose; }),
                    scripts.end());
            }
            std::vector<std::string> ids;
            ids.reserve(scripts.size());
            for (const auto& sc : scripts) {
                ids.push_back(scriptIdentity(target, sc, canon));
            }
            for (size_t i = 0; i + 1 < scripts.size(); ++i) {
                for (size_t j = i + 1; j < scripts.size(); ++j) {
                    if (ids[i] != ids[j]) continue;
                    const Block* topBlock = nullptr;
                    if (scripts[i].loose) {
                        topBlock = target.getBlock(scripts[i].stmtStart);
                    } else {
                        topBlock = scripts[i].block;
                    }
                    if (!topBlock) continue;
                    Issue iss;
                    iss.finderName = name();
                    iss.type = issueType();
                    iss.severity = defaultSeverity();
                    iss.actorName = target.name;
                    iss.scriptId = scripts[i].id;
                    iss.blockId = topBlock->id;
                    iss.hint = name();
                    out.push_back(std::move(iss));
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 12. DuplicatedScriptsCovering
// ---------------------------------------------------------------------------

class DuplicatedScriptsCoveringFinder : public IssueFinder {
public:
    std::string name() const override { return "duplicated_scripts_covering"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            Canon canon(target);
            auto scripts = collectScriptCandidates(target);
            if (ignoreLooseBlocks) {
                scripts.erase(
                    std::remove_if(scripts.begin(), scripts.end(),
                                   [](const ScriptCandidate& s) { return s.loose; }),
                    scripts.end());
            }
            std::vector<std::string> ids;
            ids.reserve(scripts.size());
            for (const auto& sc : scripts) {
                ids.push_back(scriptIdentity(target, sc, canon));
            }
            for (size_t i = 0; i + 1 < scripts.size(); ++i) {
                for (size_t j = i + 1; j < scripts.size(); ++j) {
                    if (ids[i] != ids[j]) continue;
                    const Block* topCurrent = nullptr;
                    const Block* topOther = nullptr;
                    if (scripts[i].loose) {
                        topCurrent = target.getBlock(scripts[i].stmtStart);
                        topOther = target.getBlock(scripts[j].stmtStart);
                    } else {
                        topCurrent = scripts[i].block;
                        topOther = scripts[j].block;
                    }
                    if (!topCurrent || !topOther) continue;
                    double dx = topCurrent->x - topOther->x;
                    double dy = topCurrent->y - topOther->y;
                    if (std::sqrt(dx * dx + dy * dy) >= 2.0) continue;
                    Issue iss;
                    iss.finderName = name();
                    iss.type = issueType();
                    iss.severity = defaultSeverity();
                    iss.actorName = target.name;
                    iss.scriptId = scripts[i].id;
                    iss.blockId = topCurrent->id;
                    iss.hint = name();
                    out.push_back(std::move(iss));
                }
            }
        }
    }
};

} // namespace

void registerSmellsPart1(FinderList& out) {
    out.push_back(std::make_unique<AmbiguousParameterNameUnusedFinder>());
    out.push_back(std::make_unique<BusyWaitingFinder>());
    out.push_back(std::make_unique<ClonedCodeFinder>(1, "clone_type_1"));
    out.push_back(std::make_unique<ClonedCodeFinder>(2, "clone_type_2"));
    out.push_back(std::make_unique<ClonedCodeFinder>(3, "clone_type_3"));
    out.push_back(std::make_unique<DeadCodeFinder>());
    out.push_back(std::make_unique<DeleteCloneInLoopFinder>());
    out.push_back(std::make_unique<DoubleIfFinder>());
    out.push_back(std::make_unique<DuplicatedScriptFinder>());
    out.push_back(std::make_unique<DuplicatedScriptsCoveringFinder>());
    out.push_back(std::make_unique<DuplicateSpriteFinder>());
}

} // namespace xyo::lint
