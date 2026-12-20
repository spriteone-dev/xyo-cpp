#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xyo::lint {

enum class BlockCategory {
    Motion,
    Looks,
    Sound,
    Events,
    Control,
    Sensing,
    Operators,
    Variables,
    List,
    MyBlocks,
    Pen,
    Music,
    TextToSpeech,
    Translate,
    Other
};

struct Input {
    int shadowType = 0;       // 1 = shadow, 2 = no shadow, 3 = obscured shadow
    std::string blockId;      // non-empty if pointing to another block
    int literalType = 0;      // 4..13 when literal array
    std::string literalValue; // stringified literal value
    std::string literalId;    // variable / list / broadcast ID if applicable
    bool isLiteral = false;
    bool hasObscuredShadow = false;
};

struct Field {
    std::string value;
    std::string id;
};

struct Mutation {
    std::string proccode;
    std::vector<std::string> argumentIds;
    std::vector<std::string> argumentNames;
    std::vector<std::string> argumentDefaults;
    bool warp = false;
    bool hasNext = false;
};

struct Block {
    std::string id;
    std::string opcode;
    std::string next;
    std::string parent;
    bool topLevel = false;
    bool shadow = false;
    double x = 0.0;
    double y = 0.0;
    std::map<std::string, Input> inputs;
    std::map<std::string, Field> fields;
    Mutation mutation;
    bool hasMutation = false;
};

struct Variable {
    std::string id;
    std::string name;
    std::string initialValue;
    bool isCloud = false;
};

struct ScratchList {
    std::string id;
    std::string name;
    std::vector<std::string> initialItems;
};

struct Costume {
    std::string name;
    std::string assetId;
    std::string dataFormat;
};

struct Sound {
    std::string name;
    std::string assetId;
    std::string dataFormat;
};

struct ProcedureInfo {
    std::string defBlockId;
    std::string protoBlockId;
    std::string proccode;
    std::vector<std::string> argIds;
    std::vector<std::string> argNames;
    std::vector<std::string> argDefaults;
    bool warp = false;
    std::string bodyFirstBlockId;
};

struct Target {
    std::string name;
    bool isStage = false;
    std::map<std::string, Variable> variables;       // id -> Variable
    std::map<std::string, ScratchList> lists;        // id -> ScratchList
    std::map<std::string, std::string> broadcasts;   // id -> message name
    std::vector<Costume> costumes;
    std::vector<Sound> sounds;
    std::unordered_map<std::string, Block> blocks;   // id -> Block
    std::vector<std::string> blockOrder;             // deterministic order
    std::vector<std::string> scripts;                // top-level block IDs
    std::vector<ProcedureInfo> procedures;
    bool visible = true;
    double x = 0.0;
    double y = 0.0;
    double size = 100.0;
    double direction = 90.0;
    bool draggable = false;
    std::string rotationStyle = "all around";
    int currentCostume = 0;
    double volume = 100.0;
    int layerOrder = 0;

    const Block* getBlock(const std::string& id) const {
        if (id.empty()) return nullptr;
        auto it = blocks.find(id);
        return it == blocks.end() ? nullptr : &it->second;
    }

    const ProcedureInfo* findProcedureByProccode(const std::string& proccode) const {
        for (const auto& p : procedures) {
            if (p.proccode == proccode) return &p;
        }
        return nullptr;
    }

    const ProcedureInfo* findProcedureByDefBlock(const std::string& defId) const {
        for (const auto& p : procedures) {
            if (p.defBlockId == defId) return &p;
        }
        return nullptr;
    }
};

struct Program {
    std::string name;
    std::vector<Target> targets;
    std::vector<std::string> extensions;
    std::string semver;

    const Target* stage() const {
        for (const auto& t : targets) {
            if (t.isStage) return &t;
        }
        return nullptr;
    }

    const Target* findTarget(const std::string& targetName) const {
        for (const auto& t : targets) {
            if (t.name == targetName) return &t;
        }
        return nullptr;
    }
};

// --- Opcode classification helpers ---
BlockCategory getBlockCategory(const std::string& opcode);
bool isHatBlock(const std::string& opcode);
bool isEventHat(const std::string& opcode);
bool isLoopBlock(const std::string& opcode);
bool isControlBlock(const std::string& opcode);
bool isTerminatingBlock(const std::string& opcode);
bool isReporterBlock(const std::string& opcode);
bool isBooleanBlock(const std::string& opcode);
bool isShadowOpcode(const std::string& opcode);

// --- AST traversal & inspection helpers ---
const Block* getInputBlock(const Target& target, const Block& block, const std::string& inputName);
const Input* getInput(const Block& block, const std::string& inputName);
std::string getFieldValue(const Block& block, const std::string& fieldName);
std::string getFieldId(const Block& block, const std::string& fieldName);

std::optional<double> evalStaticNumber(const Target& target, const Input& input);
std::optional<double> evalStaticNumberBlock(const Target& target, const Block& block);
std::optional<std::string> evalStaticString(const Target& target, const Input& input);
std::optional<bool> evalStaticBool(const Target& target, const Block& block);

/// Walk all blocks reachable from startBlockId (next chains, substacks, and input expressions).
void walkScript(const Target& target, const std::string& startBlockId,
                const std::function<void(const Block&)>& fn);

/// Walk only statement blocks (next chains + SUBSTACK/SUBSTACK2) starting at startBlockId.
void walkStatements(const Target& target, const std::string& startBlockId,
                    const std::function<void(const Block&)>& fn);

/// Walk only expression blocks reachable via inputs of blockId (not following next/SUBSTACK).
void walkExpressions(const Target& target, const std::string& blockId,
                     const std::function<void(const Block&)>& fn);

/// Count statements in a script (excluding hat block and shadow blocks).
int countScriptStatements(const Target& target, const std::string& startBlockId);

/// Structural equality for clone detection:
/// mode 1 = Type-1 (exact), mode 2 = Type-2 (renamed vars/literals), mode 3 = Type-3 (near-miss).
bool scriptsEqual(const Target& a, const std::string& startA,
                  const Target& b, const std::string& startB, int mode = 1);

/// Parse project.json string into Program. Returns false on error.
bool parseProjectJson(const std::string& jsonStr, Program& out, std::string* errOut = nullptr);

/// Load Program from .sb3 (zip) or .json file. Returns false on error.
bool loadProgramFromFile(const std::string& path, Program& out, std::string* errOut = nullptr);

/// Load Program from in-memory .sb3 zip bytes. Returns false on error.
bool loadProgramFromSb3Bytes(const uint8_t* data, size_t size, Program& out, std::string* errOut = nullptr);

} // namespace xyo::lint
