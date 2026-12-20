#include "xyo_lint/linter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace xyo::lint;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::cerr << "FAIL: " #cond << " (" << __FILE__ << ":"         \
                      << __LINE__ << ")\n";                                 \
            return 1;                                                       \
        }                                                                   \
    } while (false)

std::string jq(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    static const char* hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[(c >> 4) & 0xf];
                    out += hex[c & 0xf];
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out += "\"";
    return out;
}

std::string jsonStringArray(const std::vector<std::string>& values) {
    std::string out = "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out += ",";
        out += jq(values[i]);
    }
    out += "]";
    return out;
}

std::string numInput(const std::string& value) {
    return "[1,[4," + jq(value) + "]]";
}

std::string textInput(const std::string& value) {
    return "[1,[10," + jq(value) + "]]";
}

std::string blockInput(const std::string& blockId) {
    return "[2," + jq(blockId) + "]";
}

std::string broadcastInput(const std::string& name, const std::string& id) {
    return "[1,[11," + jq(name) + "," + jq(id) + "]]";
}

struct FBlock {
    std::string id;
    std::string opcode;
    std::string next;
    std::string parent;
    bool topLevel = false;
    bool shadow = false;
    std::vector<std::pair<std::string, std::string>> inputs;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<std::pair<std::string, std::string>> mutation;
};

struct FTarget {
    std::string prefix;
    int blockCounter = 0;
    std::string name;
    bool isStage = false;
    std::vector<std::pair<std::string, std::string>> variables;
    std::vector<std::pair<std::string, std::string>> lists;
    std::vector<std::pair<std::string, std::string>> broadcasts;
    std::vector<FBlock> blocks;
};

class Fixture {
public:
    FTarget& addTarget(const std::string& name, bool isStage = false) {
        FTarget t;
        t.prefix = std::string("t") + std::to_string(nextTarget_++);
        t.name = name;
        t.isStage = isStage;
        targets_.push_back(std::move(t));
        return targets_.back();
    }

    std::string toJson() const {
        std::ostringstream oss;
        oss << "{\n  \"targets\": [\n";
        for (size_t ti = 0; ti < targets_.size(); ++ti) {
            const FTarget& t = targets_[ti];
            if (ti) oss << ",\n";
            oss << "    {\"isStage\": " << (t.isStage ? "true" : "false")
                << ", \"name\": " << jq(t.name)
                << ", \"variables\": {";
            for (size_t i = 0; i < t.variables.size(); ++i) {
                if (i) oss << ", ";
                oss << jq(t.variables[i].first) << ": ["
                    << jq(t.variables[i].second) << ", 0, false]";
            }
            oss << "}, \"lists\": {";
            for (size_t i = 0; i < t.lists.size(); ++i) {
                if (i) oss << ", ";
                oss << jq(t.lists[i].first) << ": ["
                    << jq(t.lists[i].second) << ", []]";
            }
            oss << "}, \"broadcasts\": {";
            for (size_t i = 0; i < t.broadcasts.size(); ++i) {
                if (i) oss << ", ";
                oss << jq(t.broadcasts[i].first) << ": "
                    << jq(t.broadcasts[i].second);
            }
            oss << "}, \"blocks\": {";
            for (size_t bi = 0; bi < t.blocks.size(); ++bi) {
                const FBlock& b = t.blocks[bi];
                if (bi) oss << ", ";
                oss << jq(b.id) << ": {"
                    << "\"opcode\": " << jq(b.opcode)
                    << ", \"next\": " << jq(b.next)
                    << ", \"parent\": " << jq(b.parent)
                    << ", \"inputs\": {";
                for (size_t i = 0; i < b.inputs.size(); ++i) {
                    if (i) oss << ", ";
                    oss << jq(b.inputs[i].first) << ": " << b.inputs[i].second;
                }
                oss << "}, \"fields\": {";
                for (size_t i = 0; i < b.fields.size(); ++i) {
                    if (i) oss << ", ";
                    oss << jq(b.fields[i].first) << ": " << b.fields[i].second;
                }
                oss << "}, \"shadow\": " << (b.shadow ? "true" : "false")
                    << ", \"topLevel\": " << (b.topLevel ? "true" : "false")
                    << ", \"x\": 0, \"y\": 0";
                if (!b.mutation.empty()) {
                    oss << ", \"mutation\": {";
                    for (size_t i = 0; i < b.mutation.size(); ++i) {
                        if (i) oss << ", ";
                        oss << jq(b.mutation[i].first) << ": "
                            << b.mutation[i].second;
                    }
                    oss << "}";
                }
                oss << "}";
            }
            oss << "}, \"currentCostume\": 0, \"costumes\": [{\"name\": \"costume1\", "
                << "\"dataFormat\": \"svg\", \"assetId\": \"cd1\", "
                << "\"md5ext\": \"cd1.svg\", \"rotationCenterX\": 0, "
                << "\"rotationCenterY\": 0}], \"sounds\": [], \"volume\": 100, "
                << "\"layerOrder\": 0, \"visible\": true, \"x\": 0, \"y\": 0, "
                << "\"size\": 100, \"direction\": 90, \"draggable\": false, "
                << "\"rotationStyle\": \"all around\"}";
        }
        oss << "\n  ],\n  \"monitors\": [],\n  \"extensions\": [],\n"
            << "  \"meta\": {\"semver\": \"3.0.0\"}\n}\n";
        return oss.str();
    }

private:
    std::deque<FTarget> targets_;
    int nextTarget_ = 0;
};

FBlock* findBlock(FTarget& t, const std::string& id) {
    for (auto& b : t.blocks) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

void putMap(std::vector<std::pair<std::string, std::string>>& entries,
            const std::string& key, const std::string& value) {
    for (auto& e : entries) {
        if (e.first == key) {
            e.second = value;
            return;
        }
    }
    entries.push_back({key, value});
}

std::string addBlock(FTarget& t, const std::string& opcode) {
    FBlock b;
    b.id = t.prefix + "_" + std::to_string(++t.blockCounter);
    b.opcode = opcode;
    t.blocks.push_back(std::move(b));
    return t.blocks.back().id;
}

void setTopLevel(FTarget& t, const std::string& id, bool topLevel = true) {
    if (FBlock* b = findBlock(t, id)) b->topLevel = topLevel;
}

void setShadow(FTarget& t, const std::string& id, bool shadow = true) {
    if (FBlock* b = findBlock(t, id)) b->shadow = shadow;
}

void setInput(FTarget& t, const std::string& id, const std::string& name,
              const std::string& rawValue) {
    if (FBlock* b = findBlock(t, id)) putMap(b->inputs, name, rawValue);
}

void setField(FTarget& t, const std::string& id, const std::string& name,
              const std::string& value, const std::string& valueId = "") {
    if (FBlock* b = findBlock(t, id)) {
        std::string raw = "[" + jq(value) + "," +
                          (valueId.empty() ? std::string("null") : jq(valueId)) +
                          "]";
        putMap(b->fields, name, raw);
    }
}

void setNumInput(FTarget& t, const std::string& id, const std::string& name,
                 const std::string& value) {
    setInput(t, id, name, numInput(value));
}

void setTextInput(FTarget& t, const std::string& id, const std::string& name,
                  const std::string& value) {
    setInput(t, id, name, textInput(value));
}

void attachInput(FTarget& t, const std::string& parentId,
                 const std::string& inputName, const std::string& childId) {
    setInput(t, parentId, inputName, blockInput(childId));
    if (FBlock* child = findBlock(t, childId)) child->parent = parentId;
}

void chain(FTarget& t, std::initializer_list<std::string> ids) {
    std::string prev;
    for (const auto& id : ids) {
        if (!prev.empty()) {
            if (FBlock* p = findBlock(t, prev)) p->next = id;
            if (FBlock* c = findBlock(t, id)) c->parent = prev;
        }
        prev = id;
    }
}

std::string addEventHat(FTarget& t, const std::string& opcode) {
    std::string id = addBlock(t, opcode);
    setTopLevel(t, id, true);
    return id;
}

std::string addFlag(FTarget& t) {
    return addEventHat(t, "event_whenflagclicked");
}

std::string addKeyHat(FTarget& t, const std::string& key) {
    std::string id = addEventHat(t, "event_whenkeypressed");
    setField(t, id, "KEY_OPTION", key);
    return id;
}

std::string addBroadcastReceiver(FTarget& t, const std::string& name,
                                 const std::string& id) {
    std::string b = addEventHat(t, "event_whenbroadcastreceived");
    setField(t, b, "BROADCAST_OPTION", name, id);
    return b;
}

std::string addMove(FTarget& t, const std::string& steps = "10") {
    std::string id = addBlock(t, "motion_movesteps");
    setNumInput(t, id, "STEPS", steps);
    return id;
}

std::string addSay(FTarget& t, const std::string& text) {
    std::string id = addBlock(t, "looks_say");
    setTextInput(t, id, "MESSAGE", text);
    return id;
}

std::string addVariableReporter(FTarget& t, const std::string& varName,
                                const std::string& varId) {
    std::string id = addBlock(t, "data_variable");
    setField(t, id, "VARIABLE", varName, varId);
    return id;
}

void setProcMutation(FTarget& t, const std::string& id,
                     const std::string& proccode) {
    FBlock* b = findBlock(t, id);
    if (!b) return;
    putMap(b->mutation, "proccode", jq(proccode));
    putMap(b->mutation, "argumentids", jq("[]"));
    putMap(b->mutation, "argumentnames", jq("[]"));
    putMap(b->mutation, "argumentdefaults", jq("[]"));
    putMap(b->mutation, "warp", jq("false"));
}

std::string addProcedureDef(FTarget& t, const std::string& proccode) {
    std::string def = addBlock(t, "procedures_definition");
    setTopLevel(t, def, true);
    std::string proto = addBlock(t, "procedures_prototype");
    setShadow(t, proto, true);
    setProcMutation(t, proto, proccode);
    if (FBlock* p = findBlock(t, proto)) p->parent = def;
    setInput(t, def, "custom_block", "[1," + jq(proto) + "]");
    return def;
}

std::string addProcedureCall(FTarget& t, const std::string& proccode) {
    std::string id = addBlock(t, "procedures_call");
    setProcMutation(t, id, proccode);
    return id;
}

int countNonEmptyLines(const std::string& s) {
    int n = 0;
    std::istringstream iss(s);
    std::string line;
    while (std::getline(iss, line)) ++n;
    return n;
}

bool parseFixture(const std::string& json, Program& out) {
    std::string err;
    bool ok = parseProjectJson(json, out, &err);
    if (!ok) std::cerr << "fixture parse error: " << err << "\n";
    return ok;
}

LintResult runFinder(const Program& p, const std::string& name) {
    LintOptions opts;
    opts.detectors = name;
    opts.ignoreLooseBlocks = false;
    return lintProgram(p, opts);
}

bool hasFinderIssue(const LintResult& result, const std::string& name) {
    for (const auto& issue : result.issues) {
        if (issue.finderName == name) return true;
    }
    return false;
}

bool getMetric(const Program& p, const std::string& name, double& value) {
    MetricOptions opts;
    opts.metrics = name;
    auto results = extractMetrics(p, opts);
    for (const auto& row : results) {
        if (row.name == name) {
            value = row.value;
            return true;
        }
    }
    return false;
}

bool isFinite(double v) {
    return std::isfinite(v);
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

int testRegistry() {
    auto bugs = listFinders("bugs");
    auto smells = listFinders("smells");
    auto perfumes = listFinders("perfumes");
    auto all = listFinders("all");
    auto metrics = listMetrics();

    CHECK(bugs.size() >= 47);
    CHECK(smells.size() >= 44);
    CHECK(perfumes.size() >= 29);
    CHECK(metrics.size() >= 63);
    CHECK(all.size() == bugs.size() + smells.size() + perfumes.size());

    std::set<std::string> names;
    for (const auto& n : all) {
        CHECK(!n.empty());
        CHECK(names.insert(n).second);
    }
    std::set<std::string> metricNames;
    for (const auto& n : metrics) {
        CHECK(!n.empty());
        CHECK(metricNames.insert(n).second);
    }
    CHECK(listFinders("nonexistent").empty());
    return 0;
}

// ---------------------------------------------------------------------------
// Bug finders
// ---------------------------------------------------------------------------

int testComparingLiterals() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string ifb = addBlock(sp, "control_if");
        std::string eq = addBlock(sp, "operator_equals");
        setNumInput(sp, eq, "OPERAND1", "1");
        setNumInput(sp, eq, "OPERAND2", "1");
        attachInput(sp, ifb, "CONDITION", eq);
        std::string body = addMove(sp, "10");
        attachInput(sp, ifb, "SUBSTACK", body);
        chain(sp, {flag, ifb});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "comparing_literals"), "comparing_literals"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "counter"});
        std::string flag = addFlag(sp);
        std::string ifb = addBlock(sp, "control_if");
        std::string eq = addBlock(sp, "operator_equals");
        std::string var = addVariableReporter(sp, "counter", "v1");
        attachInput(sp, eq, "OPERAND1", var);
        setNumInput(sp, eq, "OPERAND2", "1");
        attachInput(sp, ifb, "CONDITION", eq);
        std::string body = addMove(sp, "10");
        attachInput(sp, ifb, "SUBSTACK", body);
        chain(sp, {flag, ifb});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "comparing_literals"), "comparing_literals"));
    }
    return 0;
}

int testForeverInsideLoop() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string outer = addBlock(sp, "control_forever");
        std::string before = addMove(sp, "10");
        std::string inner = addBlock(sp, "control_forever");
        std::string innerBody = addMove(sp, "5");
        chain(sp, {before, inner});
        attachInput(sp, outer, "SUBSTACK", before);
        attachInput(sp, inner, "SUBSTACK", innerBody);
        chain(sp, {flag, outer});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "forever_inside_loop"), "forever_inside_loop"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string forever = addBlock(sp, "control_forever");
        std::string body = addMove(sp, "10");
        attachInput(sp, forever, "SUBSTACK", body);
        chain(sp, {flag, forever});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "forever_inside_loop"), "forever_inside_loop"));
    }
    return 0;
}

int testMessageFinders() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.broadcasts.push_back({"bc1", "hello"});
        std::string receiver = addBroadcastReceiver(sp, "hello", "bc1");
        std::string body = addMove(sp, "10");
        chain(sp, {receiver, body});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        auto result = runFinder(p, "message_never_sent");
        CHECK(hasFinderIssue(result, "message_never_sent"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.broadcasts.push_back({"bc1", "hello"});
        std::string receiver = addBroadcastReceiver(sp, "hello", "bc1");
        std::string rbody = addMove(sp, "10");
        chain(sp, {receiver, rbody});
        std::string flag = addFlag(sp);
        std::string send = addBlock(sp, "event_broadcast");
        setInput(sp, send, "BROADCAST_INPUT", broadcastInput("hello", "bc1"));
        chain(sp, {flag, send});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "message_never_sent"), "message_never_sent"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.broadcasts.push_back({"bc1", "hello"});
        std::string flag = addFlag(sp);
        std::string send = addBlock(sp, "event_broadcast");
        setInput(sp, send, "BROADCAST_INPUT", broadcastInput("hello", "bc1"));
        chain(sp, {flag, send});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "message_never_received"),
                             "message_never_received"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.broadcasts.push_back({"bc1", "hello"});
        std::string receiver = addBroadcastReceiver(sp, "hello", "bc1");
        std::string rbody = addMove(sp, "10");
        chain(sp, {receiver, rbody});
        std::string flag = addFlag(sp);
        std::string send = addBlock(sp, "event_broadcast");
        setInput(sp, send, "BROADCAST_INPUT", broadcastInput("hello", "bc1"));
        chain(sp, {flag, send});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "message_never_received"),
                              "message_never_received"));
    }
    return 0;
}

int testMissingAsk() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string say = addBlock(sp, "looks_say");
        std::string answer = addBlock(sp, "sensing_answer");
        attachInput(sp, say, "MESSAGE", answer);
        chain(sp, {flag, say});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "missing_ask"), "missing_ask"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string ask = addBlock(sp, "sensing_askandwait");
        setTextInput(sp, ask, "QUESTION", "Name?");
        std::string say = addBlock(sp, "looks_say");
        std::string answer = addBlock(sp, "sensing_answer");
        attachInput(sp, say, "MESSAGE", answer);
        chain(sp, {flag, ask, say});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "missing_ask"), "missing_ask"));
    }
    return 0;
}

int testMissingPenDown() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string up = addBlock(sp, "pen_penUp");
        chain(sp, {flag, up});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "missing_pen_down"), "missing_pen_down"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string down = addBlock(sp, "pen_penDown");
        std::string up = addBlock(sp, "pen_penUp");
        chain(sp, {flag, down, up});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "missing_pen_down"), "missing_pen_down"));
    }
    return 0;
}

int testMissingWaitUntilCondition() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string wait = addBlock(sp, "control_wait_until");
        std::string body = addMove(sp, "10");
        chain(sp, {flag, wait, body});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "missing_wait_until_condition"),
                             "missing_wait_until_condition"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string wait = addBlock(sp, "control_wait_until");
        std::string cond = addBlock(sp, "operator_gt");
        setNumInput(sp, cond, "OPERAND1", "1");
        setNumInput(sp, cond, "OPERAND2", "0");
        attachInput(sp, wait, "CONDITION", cond);
        std::string body = addMove(sp, "10");
        chain(sp, {flag, wait, body});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "missing_wait_until_condition"),
                              "missing_wait_until_condition"));
    }
    return 0;
}

int testEndlessRecursion() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string def = addProcedureDef(sp, "recur");
        std::string call = addProcedureCall(sp, "recur");
        chain(sp, {def, call});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "endless_recursion"), "endless_recursion"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string def = addProcedureDef(sp, "recur");
        std::string body = addMove(sp, "10");
        chain(sp, {def, body});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "endless_recursion"), "endless_recursion"));
    }
    return 0;
}

int testCallWithoutDefinition() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string call = addProcedureCall(sp, "ghost");
        chain(sp, {flag, call});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "call_without_definition"),
                             "call_without_definition"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string def = addProcedureDef(sp, "ghost");
        std::string body = addMove(sp, "10");
        chain(sp, {def, body});
        std::string flag = addFlag(sp);
        std::string call = addProcedureCall(sp, "ghost");
        chain(sp, {flag, call});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "call_without_definition"),
                              "call_without_definition"));
    }
    return 0;
}

int testHideWithoutShow() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string hide = addBlock(sp, "looks_hide");
        std::string move = addMove(sp, "10");
        chain(sp, {flag, hide, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "hide_without_show"), "hide_without_show"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string hide = addBlock(sp, "looks_hide");
        std::string show = addBlock(sp, "looks_show");
        std::string move = addMove(sp, "10");
        chain(sp, {flag, hide, show, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "hide_without_show"), "hide_without_show"));
    }
    return 0;
}

int testNoWorkingScripts() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        addFlag(sp);
        std::string loose = addMove(sp, "10");
        setTopLevel(sp, loose, true);
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "no_working_scripts"),
                             "no_working_scripts"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "no_working_scripts"),
                              "no_working_scripts"));
    }
    return 0;
}

int testBugFinders() {
    if (testComparingLiterals()) return 1;
    if (testForeverInsideLoop()) return 1;
    if (testMessageFinders()) return 1;
    if (testMissingAsk()) return 1;
    if (testMissingPenDown()) return 1;
    if (testMissingWaitUntilCondition()) return 1;
    if (testEndlessRecursion()) return 1;
    if (testCallWithoutDefinition()) return 1;
    if (testHideWithoutShow()) return 1;
    if (testNoWorkingScripts()) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Smell finders
// ---------------------------------------------------------------------------

int testEmptyProject() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        f.addTarget("Sprite1");
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "empty_project"), "empty_project"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "empty_project"), "empty_project"));
    }
    return 0;
}

int testEmptyScript() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        addFlag(sp);
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "empty_script"), "empty_script"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "empty_script"), "empty_script"));
    }
    return 0;
}

int testEmptyControlBody() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string forever = addBlock(sp, "control_forever");
        chain(sp, {flag, forever});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "empty_control_body"),
                             "empty_control_body"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string forever = addBlock(sp, "control_forever");
        std::string body = addMove(sp, "10");
        attachInput(sp, forever, "SUBSTACK", body);
        chain(sp, {flag, forever});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "empty_control_body"),
                              "empty_control_body"));
    }
    return 0;
}

int testDeadCode() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string loose = addMove(sp, "10");
        setTopLevel(sp, loose, true);
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "dead_code"), "dead_code"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "dead_code"), "dead_code"));
    }
    return 0;
}

int testUnusedVariable() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "unusedVar"});
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "unused_variables"), "unused_variables"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "usedVar"});
        std::string flag = addFlag(sp);
        std::string set = addBlock(sp, "data_setvariableto");
        setField(sp, set, "VARIABLE", "usedVar", "v1");
        setNumInput(sp, set, "VALUE", "1");
        chain(sp, {flag, set});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "unused_variables"), "unused_variables"));
    }
    return 0;
}

int testUnnecessaryMove() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "0");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "unnecessary_move"), "unnecessary_move"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "25");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "unnecessary_move"), "unnecessary_move"));
    }
    return 0;
}

int testUnnecessaryRotation() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string turn = addBlock(sp, "motion_turnright");
        setNumInput(sp, turn, "DEGREES", "360");
        chain(sp, {flag, turn});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "unnecessary_rotation"),
                             "unnecessary_rotation"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string turn = addBlock(sp, "motion_turnright");
        setNumInput(sp, turn, "DEGREES", "90");
        chain(sp, {flag, turn});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "unnecessary_rotation"),
                              "unnecessary_rotation"));
    }
    return 0;
}

int testSpriteNaming() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "sprite_naming"), "sprite_naming"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Hero");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "sprite_naming"), "sprite_naming"));
    }
    return 0;
}

int testLongScript() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::vector<std::string> chainIds{flag};
        for (int i = 0; i < 14; ++i) chainIds.push_back(addMove(sp, "10"));
        std::string prev = flag;
        for (size_t i = 1; i < chainIds.size(); ++i) {
            chain(sp, {prev, chainIds[i]});
            prev = chainIds[i];
        }
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "long_script"), "long_script"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string a = addMove(sp, "10");
        std::string b = addMove(sp, "10");
        std::string c = addMove(sp, "10");
        chain(sp, {flag, a, b, c});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "long_script"), "long_script"));
    }
    return 0;
}

int testSmellFinders() {
    if (testEmptyProject()) return 1;
    if (testEmptyScript()) return 1;
    if (testEmptyControlBody()) return 1;
    if (testDeadCode()) return 1;
    if (testUnusedVariable()) return 1;
    if (testUnnecessaryMove()) return 1;
    if (testUnnecessaryRotation()) return 1;
    if (testSpriteNaming()) return 1;
    if (testLongScript()) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Perfume finders
// ---------------------------------------------------------------------------

int testAskAndAnswer() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string ask = addBlock(sp, "sensing_askandwait");
        setTextInput(sp, ask, "QUESTION", "What is your name?");
        std::string say = addBlock(sp, "looks_say");
        std::string answer = addBlock(sp, "sensing_answer");
        attachInput(sp, say, "MESSAGE", answer);
        chain(sp, {flag, ask, say});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "ask_and_answer_perfume"), "ask_and_answer_perfume"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string ask = addBlock(sp, "sensing_askandwait");
        setTextInput(sp, ask, "QUESTION", "What is your name?");
        std::string say = addSay(sp, "Hello");
        chain(sp, {flag, ask, say});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "ask_and_answer_perfume"), "ask_and_answer_perfume"));
    }
    return 0;
}

int testCorrectBroadcast() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.broadcasts.push_back({"bc1", "ping"});
        std::string receiver = addBroadcastReceiver(sp, "ping", "bc1");
        std::string rbody = addMove(sp, "10");
        chain(sp, {receiver, rbody});
        std::string flag = addFlag(sp);
        std::string send = addBlock(sp, "event_broadcast");
        setInput(sp, send, "BROADCAST_INPUT", broadcastInput("ping", "bc1"));
        chain(sp, {flag, send});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "correct_broadcast"), "correct_broadcast"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.broadcasts.push_back({"bc1", "ping"});
        std::string flag = addFlag(sp);
        std::string send = addBlock(sp, "event_broadcast");
        setInput(sp, send, "BROADCAST_INPUT", broadcastInput("ping", "bc1"));
        chain(sp, {flag, send});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "correct_broadcast"), "correct_broadcast"));
    }
    return 0;
}

int testCustomBlockUsage() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string def = addProcedureDef(sp, "helper");
        std::string body = addMove(sp, "10");
        chain(sp, {def, body});
        std::string flag = addFlag(sp);
        std::string call = addProcedureCall(sp, "helper");
        chain(sp, {flag, call});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "custom_block_usage"),
                             "custom_block_usage"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string def = addProcedureDef(sp, "helper");
        std::string body = addMove(sp, "10");
        chain(sp, {def, body});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "custom_block_usage"),
                              "custom_block_usage"));
    }
    return 0;
}

int testListUsage() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.lists.push_back({"l1", "items"});
        std::string flag = addFlag(sp);
        std::string add = addBlock(sp, "data_addtolist");
        setField(sp, add, "LIST", "items", "l1");
        setTextInput(sp, add, "ITEM", "x");
        chain(sp, {flag, add});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "list_usage"), "list_usage"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.lists.push_back({"l1", "items"});
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "list_usage"), "list_usage"));
    }
    return 0;
}

int testTimer() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "elapsed"});
        std::string flag = addFlag(sp);
        std::string set = addBlock(sp, "data_setvariableto");
        setField(sp, set, "VARIABLE", "elapsed", "v1");
        setNumInput(sp, set, "VALUE", "0");
        std::string forever = addBlock(sp, "control_forever");
        std::string wait = addBlock(sp, "control_wait");
        setNumInput(sp, wait, "DURATION", "0.1");
        std::string change = addBlock(sp, "data_changevariableby");
        setField(sp, change, "VARIABLE", "elapsed", "v1");
        setNumInput(sp, change, "VALUE", "1");
        chain(sp, {wait, change});
        attachInput(sp, forever, "SUBSTACK", wait);
        chain(sp, {flag, set, forever});

        // A second script also exercises the timer reporter in case the
        // implementation treats direct timer reporter usage as the perfume.
        std::string flag2 = addFlag(sp);
        std::string say = addBlock(sp, "looks_say");
        std::string timerReporter = addBlock(sp, "sensing_timer");
        attachInput(sp, say, "MESSAGE", timerReporter);
        chain(sp, {flag2, say});

        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "timer"), "timer"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "timer"), "timer"));
    }
    return 0;
}

int testUsedVariables() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "score"});
        std::string flag = addFlag(sp);
        std::string set = addBlock(sp, "data_setvariableto");
        setField(sp, set, "VARIABLE", "score", "v1");
        setNumInput(sp, set, "VALUE", "0");
        std::string say = addBlock(sp, "looks_say");
        std::string var = addVariableReporter(sp, "score", "v1");
        attachInput(sp, say, "MESSAGE", var);
        chain(sp, {flag, set, say});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(hasFinderIssue(runFinder(p, "used_variables"), "used_variables"));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "score"});
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        CHECK(!hasFinderIssue(runFinder(p, "used_variables"), "used_variables"));
    }
    return 0;
}

int testPerfumeFinders() {
    if (testAskAndAnswer()) return 1;
    if (testCorrectBroadcast()) return 1;
    if (testCustomBlockUsage()) return 1;
    if (testListUsage()) return 1;
    if (testTimer()) return 1;
    if (testUsedVariables()) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Metrics
// ---------------------------------------------------------------------------

int testScriptAndSpriteMetrics() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag1 = addFlag(sp);
        std::string move1 = addMove(sp, "10");
        chain(sp, {flag1, move1});
        std::string flag2 = addFlag(sp);
        std::string move2 = addMove(sp, "20");
        chain(sp, {flag2, move2});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        double v = 0.0;
        CHECK(getMetric(p, "script_count", v));
        CHECK(v == 2.0);
        CHECK(getMetric(p, "hat_count", v));
        CHECK(v == 2.0);
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& a = f.addTarget("Alpha");
        std::string flagA = addFlag(a);
        std::string moveA = addMove(a, "10");
        chain(a, {flagA, moveA});
        FTarget& b = f.addTarget("Beta");
        std::string flagB = addFlag(b);
        std::string moveB = addMove(b, "10");
        chain(b, {flagB, moveB});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        double v = 0.0;
        CHECK(getMetric(p, "sprite_count", v));
        CHECK(v == 2.0);
    }
    return 0;
}

int testVariableAndHatMetrics() {
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "alpha"});
        sp.variables.push_back({"v2", "beta"});
        std::string flag = addFlag(sp);
        std::string set1 = addBlock(sp, "data_setvariableto");
        setField(sp, set1, "VARIABLE", "alpha", "v1");
        setNumInput(sp, set1, "VALUE", "1");
        std::string set2 = addBlock(sp, "data_setvariableto");
        setField(sp, set2, "VARIABLE", "beta", "v2");
        setNumInput(sp, set2, "VALUE", "2");
        std::string say1 = addBlock(sp, "looks_say");
        std::string var1 = addVariableReporter(sp, "alpha", "v1");
        attachInput(sp, say1, "MESSAGE", var1);
        std::string say2 = addBlock(sp, "looks_say");
        std::string var2 = addVariableReporter(sp, "beta", "v2");
        attachInput(sp, say2, "MESSAGE", var2);
        chain(sp, {flag, set1, set2, say1, say2});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        double v = 0.0;
        CHECK(getMetric(p, "variable_count", v));
        CHECK(v == 2.0);
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        std::string key = addKeyHat(sp, "space");
        std::string turn = addBlock(sp, "motion_turnright");
        setNumInput(sp, turn, "DEGREES", "15");
        chain(sp, {key, turn});
        Program p;
        CHECK(parseFixture(f.toJson(), p));
        double v = 0.0;
        CHECK(getMetric(p, "hat_count", v));
        CHECK(v == 2.0);
    }
    return 0;
}

int testStatementAndWeightedMetrics() {
    Program pSmall;
    Program pLarge;
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        std::string say = addSay(sp, "hi");
        chain(sp, {flag, move, say});
        CHECK(parseFixture(f.toJson(), pSmall));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        std::string say = addSay(sp, "hi");
        std::string move2 = addMove(sp, "20");
        chain(sp, {flag, move, say, move2});
        CHECK(parseFixture(f.toJson(), pLarge));
    }
    double smallStatements = 0.0;
    double largeStatements = 0.0;
    CHECK(getMetric(pSmall, "statement_count", smallStatements));
    CHECK(getMetric(pLarge, "statement_count", largeStatements));
    CHECK(smallStatements >= 2.0);
    CHECK(largeStatements == smallStatements + 1.0);

    Program pSimpleControl;
    Program pComplexControl;
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        CHECK(parseFixture(f.toJson(), pSimpleControl));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string repeat = addBlock(sp, "control_repeat");
        setNumInput(sp, repeat, "TIMES", "10");
        std::string body = addMove(sp, "10");
        attachInput(sp, repeat, "SUBSTACK", body);
        std::string forever = addBlock(sp, "control_forever");
        std::string body2 = addMove(sp, "5");
        attachInput(sp, forever, "SUBSTACK", body2);
        chain(sp, {flag, repeat, forever});
        CHECK(parseFixture(f.toJson(), pComplexControl));
    }
    double simpleWeighted = 0.0;
    double complexWeighted = 0.0;
    CHECK(getMetric(pSimpleControl, "weighted_method_count", simpleWeighted));
    CHECK(getMetric(pComplexControl, "weighted_method_count", complexWeighted));
    CHECK(simpleWeighted >= 1.0);
    CHECK(complexWeighted > simpleWeighted);
    return 0;
}

int testHalsteadAndComputationalThinking() {
    Program pSimple;
    Program pRich;
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        std::string flag = addFlag(sp);
        std::string move = addMove(sp, "10");
        chain(sp, {flag, move});
        CHECK(parseFixture(f.toJson(), pSimple));
    }
    {
        Fixture f;
        f.addTarget("Stage", true);
        FTarget& sp = f.addTarget("Sprite1");
        sp.variables.push_back({"v1", "score"});
        sp.broadcasts.push_back({"bc1", "go"});
        std::string flag = addFlag(sp);
        std::string set = addBlock(sp, "data_setvariableto");
        setField(sp, set, "VARIABLE", "score", "v1");
        setNumInput(sp, set, "VALUE", "0");
        std::string repeat = addBlock(sp, "control_repeat");
        setNumInput(sp, repeat, "TIMES", "10");
        std::string move = addMove(sp, "10");
        std::string say = addSay(sp, "hello");
        chain(sp, {move, say});
        attachInput(sp, repeat, "SUBSTACK", move);
        std::string bcast = addBlock(sp, "event_broadcast");
        setInput(sp, bcast, "BROADCAST_INPUT", broadcastInput("go", "bc1"));
        std::string wait = addBlock(sp, "control_wait");
        setNumInput(sp, wait, "DURATION", "0.5");
        chain(sp, {flag, set, repeat, bcast, wait});
        CHECK(parseFixture(f.toJson(), pRich));
    }
    Program pEmpty;
    {
        Fixture f;
        f.addTarget("Stage", true);
        f.addTarget("Sprite1");
        CHECK(parseFixture(f.toJson(), pEmpty));
    }

    double simpleHalstead = 0.0;
    double richHalstead = 0.0;
    CHECK(getMetric(pSimple, "halstead_length", simpleHalstead));
    CHECK(getMetric(pRich, "halstead_length", richHalstead));
    CHECK(simpleHalstead > 0.0);
    CHECK(richHalstead > simpleHalstead);

    double emptyCt = 0.0;
    double richCt = 0.0;
    CHECK(getMetric(pEmpty, "ct_score", emptyCt));
    CHECK(getMetric(pRich, "ct_score", richCt));
    CHECK(isFinite(emptyCt));
    CHECK(isFinite(richCt));
    CHECK(richCt > 0.0);
    CHECK(richCt > emptyCt);
    return 0;
}

int testMetricSelection() {
    Fixture f;
    f.addTarget("Stage", true);
    FTarget& sp = f.addTarget("Sprite1");
    std::string flag = addFlag(sp);
    std::string move = addMove(sp, "10");
    chain(sp, {flag, move});
    Program p;
    CHECK(parseFixture(f.toJson(), p));

    MetricOptions opts;
    opts.metrics = "block_count,hat_count";
    auto selected = extractMetrics(p, opts);
    CHECK(selected.size() == 2);
    std::set<std::string> names;
    for (const auto& row : selected) {
        names.insert(row.name);
        CHECK(isFinite(row.value));
    }
    CHECK(names.count("block_count") == 1);
    CHECK(names.count("hat_count") == 1);

    MetricOptions unknown;
    unknown.metrics = "no_such_metric";
    CHECK(extractMetrics(p, unknown).empty());

    MetricOptions allOpts;
    allOpts.metrics = "all";
    auto all = extractMetrics(p, allOpts);
    CHECK(all.size() >= 63);
    return 0;
}

int testMetrics() {
    if (testScriptAndSpriteMetrics()) return 1;
    if (testVariableAndHatMetrics()) return 1;
    if (testStatementAndWeightedMetrics()) return 1;
    if (testHalsteadAndComputationalThinking()) return 1;
    if (testMetricSelection()) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Formatters
// ---------------------------------------------------------------------------

int testIssueFormatters() {
    Program p;
    p.name = "Demo \"Proj\"";

    LintResult result;
    Issue issue;
    issue.finderName = "demo_finder";
    issue.type = IssueType::Bug;
    issue.severity = IssueSeverity::High;
    issue.actorName = "Sprite1";
    issue.scriptId = "scr1";
    issue.blockId = "blk1";
    issue.hint = "hint, with \"quote\"";
    result.issues.push_back(issue);
    result.bugCount = 1;
    result.smellCount = 0;
    result.perfumeCount = 0;

    std::string console = formatIssuesConsole(p, result);
    CHECK(console.find("Project: Demo \"Proj\"\n") == 0);
    CHECK(console.find("Issues: 1 (bugs=1, smells=0, perfumes=0)\n") !=
          std::string::npos);
    CHECK(console.find("[BUG] demo_finder (Sprite1:blk1) - hint, with \"quote\"\n") !=
          std::string::npos);

    std::string json = formatIssuesJson(p, result);
    CHECK(json.find("\"project\": \"Demo \\\"Proj\\\"\"") != std::string::npos);
    CHECK(json.find("\"summary\": {\"total\": 1, \"bugs\": 1, \"smells\": 0, \"perfumes\": 0}") !=
          std::string::npos);
    CHECK(json.find("\"finder\": \"demo_finder\"") != std::string::npos);
    CHECK(json.find("\"type\": \"BUG\"") != std::string::npos);
    CHECK(json.find("\"severity\": \"HIGH\"") != std::string::npos);
    CHECK(json.find("\"sprite\": \"Sprite1\"") != std::string::npos);
    CHECK(json.find("\"script\": \"scr1\"") != std::string::npos);
    CHECK(json.find("\"block\": \"blk1\"") != std::string::npos);
    CHECK(json.find("\"hint\": \"hint, with \\\"quote\\\"\"") != std::string::npos);
    CHECK(countNonEmptyLines(json) >= 6);

    std::string csv = formatIssuesCsv(p, result);
    std::string expectedHeader =
        "project,finder,type,severity,sprite,script,block,hint\n";
    CHECK(csv.find(expectedHeader) == 0);
    CHECK(csv.find("\"Demo \"\"Proj\"\"\",demo_finder,BUG,HIGH,Sprite1,scr1,blk1,"
                   "\"hint, with \"\"quote\"\"\"\n") != std::string::npos);

    // Empty result formatting.
    LintResult empty;
    std::string emptyConsole = formatIssuesConsole(p, empty);
    CHECK(emptyConsole.find("Issues: 0 (bugs=0, smells=0, perfumes=0)") !=
          std::string::npos);
    std::string emptyJson = formatIssuesJson(p, empty);
    CHECK(emptyJson.find("\"summary\": {\"total\": 0, \"bugs\": 0, \"smells\": 0, \"perfumes\": 0}") !=
          std::string::npos);
    CHECK(emptyJson.find("\"issues\": [\n  ]") != std::string::npos);
    std::string emptyCsv = formatIssuesCsv(p, empty);
    CHECK(emptyCsv == expectedHeader);
    return 0;
}

int testMetricFormatters() {
    Program p;
    p.name = "Demo \"Proj\"";

    std::vector<MetricResult> results = {
        MetricResult{"block_count", 42.0},
        MetricResult{"hat_count", 3.5},
    };

    std::string json = formatMetricsJson(p, results);
    CHECK(json.find("\"project\": \"Demo \\\"Proj\\\"\"") != std::string::npos);
    CHECK(json.find("\"block_count\": 42") != std::string::npos);
    CHECK(json.find("\"hat_count\": 3.5") != std::string::npos);
    CHECK(json.find("\"metrics\": {\n") != std::string::npos);

    std::string csv = formatMetricsCsv(p, results);
    CHECK(csv.find("project,block_count,hat_count\n") == 0);
    CHECK(csv.find("\"Demo \"\"Proj\"\"\",42,3.5\n") != std::string::npos);

    std::string console = formatMetricsConsole(p, results);
    CHECK(console.find("Project: Demo \"Proj\"\n") == 0);
    CHECK(console.find("  block_count: 42\n") != std::string::npos);
    CHECK(console.find("  hat_count: 3.5\n") != std::string::npos);

    // Empty metric list still produces a valid document/header.
    std::vector<MetricResult> none;
    CHECK(formatMetricsJson(p, none).find("\"metrics\": {\n  }") !=
          std::string::npos);
    CHECK(formatMetricsCsv(p, none) == "project\n\"Demo \"\"Proj\"\"\"\n");
    return 0;
}

int testFormatters() {
    if (testIssueFormatters()) return 1;
    if (testMetricFormatters()) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Selection behavior
// ---------------------------------------------------------------------------

int testDetectorGroups() {
    Fixture f;
    f.addTarget("Stage", true);
    FTarget& sp = f.addTarget("Sprite1");
    sp.variables.push_back({"v1", "unusedVar"});
    sp.variables.push_back({"v2", "usedVar"});
    std::string flag = addFlag(sp);
    std::string hide = addBlock(sp, "looks_hide");
    std::string set = addBlock(sp, "data_setvariableto");
    setField(sp, set, "VARIABLE", "usedVar", "v2");
    setNumInput(sp, set, "VALUE", "1");
    std::string move = addMove(sp, "0");
    chain(sp, {flag, hide, set, move});
    Program p;
    CHECK(parseFixture(f.toJson(), p));

    LintOptions bugOnly;
    bugOnly.detectors = "bugs";
    auto bugResult = lintProgram(p, bugOnly);
    CHECK(!bugResult.issues.empty());
    CHECK(bugResult.smellCount == 0);
    CHECK(bugResult.perfumeCount == 0);
    for (const auto& issue : bugResult.issues) CHECK(issue.type == IssueType::Bug);

    LintOptions smellOnly;
    smellOnly.detectors = "smells";
    auto smellResult = lintProgram(p, smellOnly);
    CHECK(!smellResult.issues.empty());
    CHECK(smellResult.bugCount == 0);
    CHECK(smellResult.perfumeCount == 0);
    for (const auto& issue : smellResult.issues) CHECK(issue.type == IssueType::Smell);

    LintOptions perfumeOnly;
    perfumeOnly.detectors = "perfumes";
    auto perfumeResult = lintProgram(p, perfumeOnly);
    CHECK(perfumeResult.bugCount == 0);
    CHECK(perfumeResult.smellCount == 0);
    CHECK(!perfumeResult.issues.empty());
    for (const auto& issue : perfumeResult.issues) {
        CHECK(issue.type == IssueType::Perfume);
    }

    LintOptions unknown;
    unknown.detectors = "this_finder_does_not_exist";
    auto unknownResult = lintProgram(p, unknown);
    CHECK(unknownResult.issues.empty());

    LintOptions explicitFinder;
    explicitFinder.detectors = "unnecessary_move";
    auto explicitResult = lintProgram(p, explicitFinder);
    CHECK(hasFinderIssue(explicitResult, "unnecessary_move"));
    for (const auto& issue : explicitResult.issues) {
        CHECK(issue.finderName == "unnecessary_move");
    }
    return 0;
}

} // namespace

int main() {
    if (testRegistry()) return 1;
    if (testBugFinders()) return 1;
    if (testSmellFinders()) return 1;
    if (testPerfumeFinders()) return 1;
    if (testMetrics()) return 1;
    if (testFormatters()) return 1;
    if (testDetectorGroups()) return 1;
    std::cout << "All xyo-lint tests passed.\n";
    return 0;
}
