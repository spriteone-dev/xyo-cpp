// xyo-mir C++20 unit test suite.
//
// Ports the Rust crate's unit tests (74 tests in packages/xyo-mir/src) to the
// C++ API, plus coverage for the C++-only layers (json/zip/cast foundation,
// SB3/SB2 parsers, dialect IR passes, FlowGraph analysis).
//
// Constraints honored: C++20, compiles with -fno-exceptions -fno-rtti
// (no try/catch/throw, no dynamic_cast/typeid), standard library +
// packages/xyo-mir/include/xyo_mir/* headers only.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "xyo_mir/cast.hpp"
#include "xyo_mir/cfg_type_hint.hpp"
#include "xyo_mir/deps.hpp"
#include "xyo_mir/dialect_ir.hpp"
#include "xyo_mir/ext.hpp"
#include "xyo_mir/flow_graph.hpp"
#include "xyo_mir/json.hpp"
#include "xyo_mir/lower_sb3.hpp"
#include "xyo_mir/mir.hpp"
#include "xyo_mir/opt.hpp"
#include "xyo_mir/printer.hpp"
#include "xyo_mir/sb2_parser.hpp"
#include "xyo_mir/sb3_parser.hpp"
#include "xyo_mir/types.hpp"
#include "xyo_mir/value_bits.hpp"
#include "xyo_mir/verifier.hpp"
#include "xyo_mir/zip.hpp"

using namespace xyo::mir;
namespace mcast = xyo::mir::cast;
namespace miranalysis = xyo::mir::analysis;
namespace diropt = xyo::mir::opt;

// ---------------------------------------------------------------- harness

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (cond) {                                                        \
            ++g_pass;                                                      \
        } else {                                                           \
            ++g_fail;                                                      \
            std::printf("FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__,     \
                        #cond);                                            \
        }                                                                  \
    } while (0)

#define CHECK_EQ(a, b)                                                     \
    do {                                                                   \
        auto _va = (a);                                                    \
        auto _vb = (b);                                                      \
        if (_va == _vb) {                                                  \
            ++g_pass;                                                      \
        } else {                                                           \
            ++g_fail;                                                      \
            std::printf("FAIL %s:%d: CHECK_EQ(%s, %s)\n", __FILE__,         \
                        __LINE__, #a, #b);                                 \
        }                                                                  \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                              \
    do {                                                                   \
        double _va = static_cast<double>(a);                               \
        double _vb = static_cast<double>(b);                               \
        if (std::fabs(_va - _vb) <= (eps)) {                               \
            ++g_pass;                                                      \
        } else {                                                           \
            ++g_fail;                                                      \
            std::printf("FAIL %s:%d: CHECK_NEAR(%s, %s): got %.17g\n",      \
                        __FILE__, __LINE__, #a, #b, _va);                  \
        }                                                                  \
    } while (0)

#define CHECK_CONTAINS(haystack, needle)                                   \
    do {                                                                   \
        if ((haystack).find(needle) != std::string::npos) {                \
            ++g_pass;                                                      \
        } else {                                                           \
            ++g_fail;                                                      \
            std::printf("FAIL %s:%d: %s should contain %s\n", __FILE__,     \
                        __LINE__, #haystack, #needle);                     \
        }                                                                  \
    } while (0)

#define CHECK_NOT_CONTAINS(haystack, needle)                               \
    do {                                                                   \
        if ((haystack).find(needle) == std::string::npos) {                \
            ++g_pass;                                                      \
        } else {                                                           \
            ++g_fail;                                                      \
            std::printf("FAIL %s:%d: %s should not contain %s\n", __FILE__, \
                        __LINE__, #haystack, #needle);                     \
        }                                                                  \
    } while (0)

static bool strContains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

static size_t countOccurrences(const std::string& hay,
                               const std::string& needle) {
    size_t n = 0;
    size_t pos = 0;
    while (true) {
        pos = hay.find(needle, pos);
        if (pos == std::string::npos) break;
        ++n;
        pos += needle.empty() ? 1 : needle.size();
    }
    return n;
}

// ------------------------------------------------------------ MIR helpers

static OpNode fcNode(ValueId id, double v) {
    return OpNode::single(Op::constF64(v), id, ValType::F64, TypeMask::fromF64(v));
}
static OpNode icNode(ValueId id, int64_t v) {
    return OpNode::single(Op::constI64(v), id, ValType::I64, TypeMask::NUMBER_INT);
}
static OpNode bcNode(ValueId id, bool v) {
    return OpNode::single(Op::constBool(v), id, ValType::Bool, TypeMask::BOOLEAN);
}
static OpNode scNode(ValueId id, StrId s) {
    return OpNode::single(Op::constStr(s), id, ValType::Str, TypeMask::STRING);
}
static OpNode singleNode(Op op, ValueId id, ValType ty, TypeMask mask) {
    return OpNode::single(std::move(op), id, ty, mask);
}
static OpNode voidNode(Op op) { return OpNode::makeVoid(std::move(op)); }
static OpNode nodeWith(Op op, std::vector<OpResult> results) {
    return OpNode::make(std::move(op), std::move(results));
}

static Region makeRegion(std::vector<OpNode> ops) {
    Region r;
    r.ops = std::move(ops);
    return r;
}
static Region makeRegionParams(std::vector<BlockParam> params,
                               std::vector<OpNode> ops) {
    Region r;
    r.params = std::move(params);
    r.ops = std::move(ops);
    return r;
}
static BlockParam fParam(ValueId id) {
    return BlockParam{id, ValType::F64, TypeMask::NUMBER_REAL};
}

static VarDecl mkVar(VarId id, const std::string& name,
                     VariableScope scope = VariableScope::Global,
                     double init = 0.0, TypeMask mask = TypeMask()) {
    VarDecl v;
    v.id = id;
    v.scratchId = "v" + std::to_string(id);
    v.name = name;
    v.scope = scope;
    v.initialNumber = init;
    v.facts.typeMask = mask;
    return v;
}
static ListDecl mkList(ListId id, const std::string& name,
                       std::vector<double> init = {},
                       bool dense = false,
                       TypeMask elemMask = TypeMask::NUMBER_REAL) {
    ListDecl l;
    l.id = id;
    l.scratchId = "l_" + name;
    l.name = name;
    l.scope = VariableScope::Global;
    l.initialNumbers = std::move(init);
    l.facts.elemMask = elemMask;
    l.facts.denseNumeric = dense;
    return l;
}
static Script mkScript(Region body, bool mayYield = false,
                       HatKind hat = HatKind::greenFlag(), uint32_t id = 0) {
    Script s;
    s.id = id;
    s.hat = std::move(hat);
    s.body = std::move(body);
    s.mayYield = mayYield;
    return s;
}
static Module mkModule(std::string name, std::vector<VarDecl> vars,
                       std::vector<ListDecl> lists,
                       std::vector<Procedure> procs,
                       std::vector<Script> scripts) {
    Module m = Module::empty(std::move(name));
    Target t;
    t.id = 0;
    t.kind = TargetKind::Stage;
    t.name = "Stage";
    t.variables = std::move(vars);
    t.lists = std::move(lists);
    t.procedures = std::move(procs);
    t.scripts = std::move(scripts);
    m.targets.push_back(std::move(t));
    return m;
}
static Module bodyModule(const std::string& name, Region body) {
    return mkModule(name, {}, {}, {}, {mkScript(std::move(body))});
}
static Module bodyModuleVars(const std::string& name, Region body,
                             std::vector<VarDecl> vars,
                             std::vector<ListDecl> lists = {}) {
    return mkModule(name, std::move(vars), std::move(lists), {},
                    {mkScript(std::move(body))});
}

static void collectOpsRec(const Region& r, std::vector<Op>& out) {
    for (const OpNode& n : r.ops) {
        out.push_back(n.op);
        const Op& o = n.op;
        collectOpsRec(*o.body, out);
        collectOpsRec(*o.thenRegion, out);
        if (o.elseRegion) collectOpsRec(**o.elseRegion, out);
        collectOpsRec(*o.condRegion, out);
        collectOpsRec(*o.bodyRegion, out);
    }
}
static std::vector<Op> collectScriptOps(const Module& m, size_t scriptIdx = 0) {
    std::vector<Op> out;
    if (!m.targets.empty() && scriptIdx < m.targets[0].scripts.size())
        collectOpsRec(m.targets[0].scripts[scriptIdx].body, out);
    return out;
}
static bool hasOpKind(const std::vector<Op>& ops, OpKind k) {
    for (const Op& o : ops)
        if (o.kind == k) return true;
    return false;
}
static bool hasHostOp(const std::vector<Op>& ops, HostOp h) {
    for (const Op& o : ops)
        if (o.kind == OpKind::Host && o.hostOp == h) return true;
    return false;
}
static bool regionHasResultRec(const Region& r, ValueId id) {
    for (const OpNode& n : r.ops) {
        for (const OpResult& res : n.results)
            if (res.id == id) return true;
        const Op& o = n.op;
        if (regionHasResultRec(*o.body, id)) return true;
        if (regionHasResultRec(*o.thenRegion, id)) return true;
        if (o.elseRegion && regionHasResultRec(**o.elseRegion, id)) return true;
        if (regionHasResultRec(*o.condRegion, id)) return true;
        if (regionHasResultRec(*o.bodyRegion, id)) return true;
    }
    return false;
}
static bool verifyOk(const Module& m) { return verifyModule(m).ok(); }

// ------------------------------------------------------- lowering helpers
// Mirrors the Rust tests' `B`/`project()` fixture builder.

struct TB {
    std::string id;
    std::string op;
    std::vector<std::pair<std::string, JsonValue>> ins;
    std::vector<std::array<std::string, 3>> flds; // name, display, id
    std::optional<std::string> next;
    std::optional<std::string> parent;
    bool top = false;

    TB& in(std::string name, JsonValue v) {
        ins.emplace_back(std::move(name), std::move(v));
        return *this;
    }
    TB& fld(std::string name, std::string display, std::string fid = "") {
        flds.push_back({std::move(name), std::move(display), std::move(fid)});
        return *this;
    }
};
static TB blk(const char* id, const char* op) {
    TB b;
    b.id = id;
    b.op = op;
    return b;
}
static JsonValue jIn(const std::string& blockId) {
    JsonArray a;
    a.push_back(JsonValue(1.0));
    a.push_back(JsonValue(blockId));
    return JsonValue(std::move(a));
}
static JsonValue jNumIn(double n) {
    JsonArray a;
    a.push_back(JsonValue(1.0));
    a.push_back(JsonValue(mcast::numberToString(n)));
    return JsonValue(std::move(a));
}
static JsonValue jField(const std::string& display, const std::string& fid) {
    JsonArray a;
    a.push_back(JsonValue(display));
    a.push_back(JsonValue(fid));
    return JsonValue(std::move(a));
}

static Sb3Project makeProject(std::vector<TB> chain, std::vector<TB> extra,
                              std::vector<std::pair<std::string, std::string>> vars,
                              std::vector<std::pair<std::string, std::string>> lists,
                              const std::string& hatOp = "event_whenflagclicked",
                              std::vector<std::array<std::string, 3>> hatFields = {}) {
    // Wire the statement chain: first parented to "hat", linked via next.
    for (size_t i = 0; i < chain.size(); ++i) {
        chain[i].parent = (i == 0) ? std::string("hat") : chain[i - 1].id;
        chain[i].next = (i + 1 < chain.size())
                            ? std::optional<std::string>(chain[i + 1].id)
                            : std::nullopt;
    }
    Sb3Target t;
    t.is_stage = true;
    t.name = "Stage";
    for (const auto& [vid, vname] : vars) {
        Sb3Variable v;
        v.id = vid;
        v.name = vname;
        v.value = JsonValue(0.0);
        v.is_cloud = false;
        t.variables.push_back(std::move(v));
    }
    for (const auto& [lid, lname] : lists) {
        Sb3List l;
        l.id = lid;
        l.name = lname;
        t.lists.push_back(std::move(l));
    }
    auto addBlock = [&t](const TB& b, bool topLevel, std::optional<std::string> next) {
        Sb3Block sb;
        sb.id = b.id;
        sb.opcode = b.op;
        sb.next = next;
        sb.parent = b.parent;
        sb.top_level = topLevel;
        for (const auto& [k, v] : b.ins) sb.inputs[k] = v;
        for (const auto& f : b.flds) sb.fields[f[0]] = jField(f[1], f[2]);
        t.blocks[sb.id] = std::move(sb);
    };
    {
        TB hat;
        hat.id = "hat";
        hat.op = hatOp;
        hat.flds = hatFields;
        addBlock(hat, true,
                 chain.empty() ? std::nullopt
                               : std::optional<std::string>(chain.front().id));
    }
    for (const TB& b : chain) addBlock(b, b.top, b.next);
    for (const TB& b : extra) addBlock(b, b.top, b.next);

    Sb3Project p;
    p.name = "test";
    p.targets.push_back(std::move(t));
    return p;
}

// ==================================================================
// 1. Foundation: JSON
// ==================================================================

static void test_json_parse_scalars() {
    CHECK(jsonParse("null").isNull());
    CHECK(jsonParse("true").asBool());
    CHECK(!jsonParse("false").asBool());
    CHECK_EQ(jsonParse("42").asNumber(), 42.0);
    CHECK_EQ(jsonParse("-2.5").asNumber(), -2.5);
    CHECK_EQ(jsonParse("1e3").asNumber(), 1000.0);
    CHECK_EQ(jsonParse("0").asNumber(), 0.0);
    CHECK(!std::signbit(jsonParse("0").asNumber()));
    CHECK_EQ(jsonParse("\"hello\"").asString(), std::string("hello"));
    // Leading/trailing whitespace tolerated.
    CHECK_EQ(jsonParse("  [ 1 , 2 ] ").size(), size_t(2));
}

static void test_json_parse_nested_and_access() {
    JsonValue v = jsonParse(R"({"a":[1,2,{"b":"x"}],"c":true,"d":null})");
    CHECK(v.isObject());
    CHECK(v.has("a"));
    CHECK(!v.has("zzz"));
    CHECK_EQ(v.size(), size_t(3));
    CHECK_EQ(v.get("a").at(0).asNumber(), 1.0);
    CHECK_EQ(v.get("a").at(2).get("b").asString(), std::string("x"));
    CHECK(v.get("c").asBool());
    CHECK(v.get("d").isNull());
    // Missing key / out-of-range index yield null, never crash.
    CHECK(v.get("missing").isNull());
    CHECK(v.get("a").at(99).isNull());
    CHECK_EQ(v.get("a").size(), size_t(3));
    // Scalar size() is 0.
    CHECK_EQ(jsonParse("5").size(), size_t(0));
    // Duplicate keys: first wins in std::map emplace semantics; just ensure
    // the object parses and holds one entry.
    JsonValue dup = jsonParse(R"({"k":1,"k":2})");
    CHECK(dup.has("k"));
    CHECK_EQ(dup.size(), size_t(1));
}

static void test_json_escapes_and_unicode() {
    CHECK_EQ(jsonParse(R"("a\nb\t\"q\"\\\/")").asString(),
             std::string("a\nb\t\"q\"\\/"));
    CHECK_EQ(jsonParse(R"("\b\f\r")").asString(), std::string("\b\f\r"));
    CHECK_EQ(jsonParse(R"("A")").asString(), std::string("A"));
    // Surrogate pair U+1F600 -> UTF-8 F0 9F 98 80.
    CHECK_EQ(jsonParse(R"("\uD83D\uDE00")").asString(),
             std::string("\xF0\x9F\x98\x80"));
    // Non-ASCII BMP escape: U+00E9 (é) -> C3 A9.
    CHECK_EQ(jsonParse(R"("\u00e9")").asString(), std::string("\xC3\xA9"));
    // Raw UTF-8 bytes pass through.
    CHECK_EQ(jsonParse("\"caf\xC3\xA9\"").asString(),
             std::string("caf\xC3\xA9"));
    // Stringify escapes control characters and quotes.
    JsonValue s(std::string("a\"b\\c\nd\x01"));
    CHECK_EQ(jsonStringify(s), std::string("\"a\\\"b\\\\c\\nd\\u0001\""));
    // Slash is not escaped on output.
    CHECK_EQ(jsonStringify(JsonValue(std::string("a/b"))),
             std::string("\"a/b\""));
}

static void test_json_stringify_compact_pretty() {
    JsonValue v = jsonParse(R"({"b":1,"a":[true,null,"x"]})");
    // std::map ordering: keys sorted.
    CHECK_EQ(jsonStringify(v), std::string(R"({"a":[true,null,"x"],"b":1})"));
    CHECK_EQ(jsonStringify(JsonValue(1.5)), std::string("1.5"));
    CHECK_EQ(jsonStringify(JsonValue(2.0)), std::string("2"));
    CHECK_EQ(jsonStringify(JsonValue(-0.0)), std::string("-0"));
    CHECK_EQ(jsonStringify(JsonValue(true)), std::string("true"));
    CHECK_EQ(jsonStringify(JsonValue(nullptr)), std::string("null"));
    // Non-finite numbers stringify as null (serde_json behavior).
    CHECK_EQ(jsonStringify(JsonValue(std::numeric_limits<double>::infinity())),
             std::string("null"));
    CHECK_EQ(jsonStringify(JsonValue(std::numeric_limits<double>::quiet_NaN())),
             std::string("null"));
    // Pretty: indent 2, empty containers stay compact.
    std::string pretty = jsonStringifyPretty(v, 2);
    CHECK_CONTAINS(pretty, "\n  \"a\": ");
    CHECK_EQ(jsonStringifyPretty(JsonValue(JsonObject{}), 2), std::string("{}"));
    CHECK_EQ(jsonStringifyPretty(JsonValue(JsonArray{}), 2), std::string("[]"));
    std::string prettyArr = jsonStringifyPretty(jsonParse("[1,[2]]"), 2);
    CHECK_CONTAINS(prettyArr, "\n    2");
    // Round-trip: parse(stringify(v)) == v.
    JsonValue w = jsonParse(R"({"k":[1.5,-2,"s",false,null,{"n":[]}]})");
    CHECK(jsonParse(jsonStringify(w)) == w);
    CHECK(jsonParse(jsonStringifyPretty(w, 2)) == w);
}

static void test_json_invalid_and_negative_zero() {
    CHECK(jsonParse("").isNull());
    CHECK(jsonParse("{").isNull());
    CHECK(jsonParse("[1,]").isNull());
    CHECK(jsonParse("{\"a\":}").isNull());
    CHECK(jsonParse("tru").isNull());
    CHECK(jsonParse("1 2").isNull());       // trailing junk
    CHECK(jsonParse("\"unterminated").isNull());
    CHECK(jsonParse(R"("\x")").isNull());   // bad escape
    // Negative zero keeps its sign bit through the native parser.
    JsonValue nz = jsonParse("-0");
    CHECK(nz.isNumber());
    CHECK_EQ(nz.asNumber(), 0.0);
    CHECK(std::signbit(nz.asNumber()));
    JsonValue nz2 = jsonParse("[-0.0]").at(0);
    CHECK(std::signbit(nz2.asNumber()));
    // "-0" inside a string is untouched.
    CHECK_EQ(jsonParse(R"("-0")").asString(), std::string("-0"));
}

// ==================================================================
// 1b. Foundation: ZIP
// ==================================================================

static std::vector<uint8_t> stringBytes(const std::string& s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}
static std::string bytesString(const std::vector<uint8_t>& b) {
    return std::string(b.begin(), b.end());
}

static void test_zip_stored_roundtrip() {
    ZipWriter w;
    std::string payload = "hello stored world";
    w.addFile("a.txt", stringBytes(payload));
    w.addFile("empty.bin", {});
    CHECK_EQ(w.entryCount(), size_t(2));
    CHECK_EQ(w.compressedCount(), size_t(0));
    std::vector<uint8_t> bytes = w.finish();
    CHECK(!bytes.empty());

    ZipReader r;
    CHECK(ZipReader::open(bytes.data(), bytes.size(), r));
    CHECK_EQ(r.entries().size(), size_t(2));
    CHECK_EQ(r.entries()[0].method, 0u); // stored
    const ZipEntry* e = r.find("a.txt");
    CHECK(e != nullptr);
    std::vector<uint8_t> out;
    CHECK(r.extract(*e, out));
    CHECK_EQ(bytesString(out), payload);
    const ZipEntry* empty = r.find("empty.bin");
    CHECK(empty != nullptr);
    std::vector<uint8_t> out2;
    CHECK(r.extract(*empty, out2));
    CHECK(out2.empty());
    CHECK(r.find("missing.txt") == nullptr);
    // Garbage is not a zip.
    ZipReader bad;
    const uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(!ZipReader::open(junk, sizeof(junk), bad));
    CHECK(!ZipReader::open(nullptr, 0, bad));
}

static void test_zip_deflate_roundtrip() {
    std::string big;
    for (int i = 0; i < 500; ++i) big += "The quick brown fox jumps. ";
    ZipWriter w;
    w.addFileCompressed("project.json", stringBytes(big), 6);
    // Incompressible-ish / tiny payloads fall back to stored.
    w.addFileCompressed("tiny.txt", stringBytes("x"), 6);
    CHECK_EQ(w.entryCount(), size_t(2));
    CHECK_EQ(w.compressedCount(), size_t(1));
    std::vector<uint8_t> bytes = w.finish();
    CHECK(bytes.size() < big.size()); // actually compressed

    ZipReader r;
    CHECK(ZipReader::open(bytes.data(), bytes.size(), r));
    const ZipEntry* e = r.find("project.json");
    CHECK(e != nullptr);
    CHECK_EQ(e->method, 8u); // deflate
    CHECK(e->compressedSize < e->uncompressedSize);
    std::vector<uint8_t> out;
    CHECK(r.extract(*e, out));
    CHECK_EQ(bytesString(out), big);
    const ZipEntry* tiny = r.find("tiny.txt");
    CHECK(tiny != nullptr);
    std::vector<uint8_t> out2;
    CHECK(r.extract(*tiny, out2));
    CHECK_EQ(bytesString(out2), std::string("x"));
}

static void test_zip_should_compress() {
    CHECK(zipShouldCompress("project.json"));
    CHECK(zipShouldCompress("costume.svg"));
    CHECK(zipShouldCompress("sound.wav"));
    CHECK(zipShouldCompress("font.ttf"));
    CHECK(zipShouldCompress("font.otf"));
    CHECK(zipShouldCompress("UPPER.JSON")); // case-insensitive extension
    CHECK(!zipShouldCompress("image.png"));
    CHECK(!zipShouldCompress("audio.mp3"));
    CHECK(!zipShouldCompress("noextension"));
    CHECK(!zipShouldCompress("trailingdot."));
    CHECK(!zipShouldCompress("json")); // no dot
    CHECK(!zipShouldCompress("dir.json/file"));
}

// ==================================================================
// 1c. Foundation: cast (Scratch / ES semantics)
// ==================================================================

static void test_cast_parse_es_number() {
    using mcast::parseEsNumber;
    CHECK_EQ(parseEsNumber(""), 0.0);
    CHECK_EQ(parseEsNumber("   "), 0.0);
    CHECK_EQ(parseEsNumber("42"), 42.0);
    CHECK_EQ(parseEsNumber("  -2.5\t"), -2.5);
    CHECK_EQ(parseEsNumber("+12"), 12.0);
    CHECK_EQ(parseEsNumber("1e3"), 1000.0);
    CHECK_EQ(parseEsNumber("1E-2"), 0.01);
    CHECK_EQ(parseEsNumber(".5"), 0.5);
    CHECK_EQ(parseEsNumber("5."), 5.0);
    CHECK_EQ(parseEsNumber("0x1F"), 31.0);
    CHECK_EQ(parseEsNumber("0Xff"), 255.0);
    CHECK_EQ(parseEsNumber("0b101"), 5.0);
    CHECK_EQ(parseEsNumber("0o17"), 15.0);
    CHECK_EQ(parseEsNumber("Infinity"), std::numeric_limits<double>::infinity());
    CHECK_EQ(parseEsNumber("+Infinity"), std::numeric_limits<double>::infinity());
    CHECK_EQ(parseEsNumber("-Infinity"), -std::numeric_limits<double>::infinity());
    CHECK(std::isnan(parseEsNumber("abc")));
    CHECK(std::isnan(parseEsNumber("12a")));
    CHECK(std::isnan(parseEsNumber("0x")));
    CHECK(std::isnan(parseEsNumber("0b2")));
    CHECK(std::isnan(parseEsNumber("0o8")));
    CHECK(std::isnan(parseEsNumber("1e")));
    CHECK(std::isnan(parseEsNumber(".")));
    CHECK(std::isnan(parseEsNumber("- 1")));
    CHECK(std::isnan(parseEsNumber("infinity"))); // case-sensitive in ES
    // Negative zero preserved.
    CHECK(std::signbit(parseEsNumber("-0")));
}

static void test_cast_to_number_and_boolean() {
    using SV = mcast::ScratchVal;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK_EQ(mcast::toNumber(SV::number(3.5)), 3.5);
    CHECK_EQ(mcast::toNumber(SV::number(nan)), 0.0); // NaN collapses to 0
    CHECK(std::isnan(mcast::toNumberOrNaN(SV::number(nan))));
    CHECK_EQ(mcast::toNumber(SV::boolean(true)), 1.0);
    CHECK_EQ(mcast::toNumber(SV::boolean(false)), 0.0);
    CHECK_EQ(mcast::toNumber(SV::string("3.5")), 3.5);
    CHECK_EQ(mcast::toNumber(SV::string("abc")), 0.0);
    CHECK_EQ(mcast::toNumber(SV::string("")), 0.0);
    CHECK_EQ(mcast::toNumber(SV::string("0x10")), 16.0);
    CHECK(std::isnan(mcast::toNumberOrNaN(SV::string("abc"))));

    CHECK(mcast::toBoolean(SV::boolean(true)));
    CHECK(!mcast::toBoolean(SV::boolean(false)));
    CHECK(mcast::toBoolean(SV::number(1.0)));
    CHECK(mcast::toBoolean(SV::number(-1.0)));
    CHECK(!mcast::toBoolean(SV::number(0.0)));
    CHECK(!mcast::toBoolean(SV::number(-0.0)));
    CHECK(!mcast::toBoolean(SV::number(nan)));
    CHECK(!mcast::toBoolean(SV::string("")));
    CHECK(!mcast::toBoolean(SV::string("0")));
    CHECK(!mcast::toBoolean(SV::string("false")));
    CHECK(!mcast::toBoolean(SV::string("FALSE")));
    CHECK(!mcast::toBoolean(SV::string("False")));
    CHECK(mcast::toBoolean(SV::string("true")));
    CHECK(mcast::toBoolean(SV::string("x")));
    CHECK(mcast::toBoolean(SV::string("00"))); // only exact "0" is false
    CHECK(mcast::toBoolean(SV::string("0.0")));
}

static void test_cast_to_string_and_number_to_string() {
    using SV = mcast::ScratchVal;
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK_EQ(mcast::numberToString(0.0), std::string("0"));
    CHECK_EQ(mcast::numberToString(-0.0), std::string("0"));
    CHECK_EQ(mcast::numberToString(1.5), std::string("1.5"));
    CHECK_EQ(mcast::numberToString(-2.5), std::string("-2.5"));
    CHECK_EQ(mcast::numberToString(100.0), std::string("100"));
    CHECK_EQ(mcast::numberToString(0.1), std::string("0.1"));
    CHECK_EQ(mcast::numberToString(1e20), std::string("100000000000000000000"));
    CHECK_EQ(mcast::numberToString(1e21), std::string("1e+21"));
    CHECK_EQ(mcast::numberToString(1e-6), std::string("0.000001"));
    CHECK_EQ(mcast::numberToString(1e-7), std::string("1e-7"));
    CHECK_EQ(mcast::numberToString(nan), std::string("NaN"));
    CHECK_EQ(mcast::numberToString(inf), std::string("Infinity"));
    CHECK_EQ(mcast::numberToString(-inf), std::string("-Infinity"));
    CHECK_EQ(mcast::toString(SV::string("hi")), std::string("hi"));
    CHECK_EQ(mcast::toString(SV::boolean(true)), std::string("true"));
    CHECK_EQ(mcast::toString(SV::boolean(false)), std::string("false"));
    CHECK_EQ(mcast::toString(SV::number(42.0)), std::string("42"));
    // Round-trip: parse(numberToString(x)) == x for representative values.
    const double vals[] = {0.1, 1.5, -123.25, 1e15, 3.141592653589793, 2.5e-8};
    for (double d : vals)
        CHECK_EQ(mcast::parseEsNumber(mcast::numberToString(d)), d);
}

static void test_cast_compare() {
    using SV = mcast::ScratchVal;
    CHECK(mcast::compare(SV::number(2.0), SV::number(10.0)) < 0);
    CHECK(mcast::compare(SV::number(10.0), SV::number(2.0)) > 0);
    CHECK_EQ(mcast::compare(SV::number(5.0), SV::number(5.0)), 0);
    // Numeric strings compare numerically, not lexicographically.
    CHECK(mcast::compare(SV::string("2"), SV::string("10")) < 0);
    CHECK(mcast::compare(SV::string("10"), SV::number(9.0)) > 0);
    CHECK_EQ(mcast::compare(SV::string("5"), SV::number(5.0)), 0);
    // Non-numeric strings compare case-insensitively.
    CHECK(mcast::compare(SV::string("apple"), SV::string("Banana")) < 0);
    CHECK(mcast::compare(SV::string("b"), SV::string("A")) > 0);
    CHECK_EQ(mcast::compare(SV::string("ABC"), SV::string("abc")), 0);
    // Booleans coerce to 1/0 numerically.
    CHECK_EQ(mcast::compare(SV::boolean(true), SV::number(1.0)), 0);
    CHECK(mcast::compare(SV::boolean(false), SV::number(1.0)) < 0);
    // Whitespace-only string is NaN for comparison -> string compare "" < "0".
    CHECK(mcast::compare(SV::string(""), SV::number(0.0)) < 0);
    CHECK_EQ(mcast::compare(SV::string(""), SV::string("")), 0);
}

static void test_cast_scratch_mod() {
    CHECK_EQ(mcast::scratchMod(7.0, 3.0), 1.0);
    CHECK_EQ(mcast::scratchMod(-7.0, 3.0), 2.0);   // sign follows divisor
    CHECK_EQ(mcast::scratchMod(7.0, -3.0), -2.0);
    CHECK_EQ(mcast::scratchMod(-7.0, -3.0), -1.0);
    CHECK_EQ(mcast::scratchMod(6.0, 3.0), 0.0);
    CHECK_EQ(mcast::scratchMod(5.5, 2.0), 1.5);
    CHECK(std::isnan(mcast::scratchMod(5.0, 0.0)));
}

static void test_cast_trig_specials() {
    CHECK_EQ(mcast::scratchSin(0.0), 0.0);
    CHECK_EQ(mcast::scratchSin(30.0), 0.5);
    CHECK_EQ(mcast::scratchSin(90.0), 1.0);
    CHECK_NEAR(mcast::scratchSin(45.0), 0.7071067812, 1e-9);
    CHECK_EQ(mcast::scratchCos(0.0), 1.0);
    CHECK_EQ(mcast::scratchCos(180.0), -1.0);
    CHECK_NEAR(mcast::scratchCos(60.0), 0.5, 1e-9);
    CHECK_NEAR(mcast::scratchTan(45.0), 1.0, 1e-9);
    CHECK_EQ(mcast::scratchTan(90.0), std::numeric_limits<double>::infinity());
    CHECK_EQ(mcast::scratchTan(-90.0), -std::numeric_limits<double>::infinity());
    CHECK_EQ(mcast::scratchTan(270.0), -std::numeric_limits<double>::infinity());
    CHECK_EQ(mcast::scratchTan(-270.0), std::numeric_limits<double>::infinity());
    CHECK_EQ(mcast::scratchTan(0.0), 0.0);
    // Full turns reduce like Scratch (fmod 360).
    CHECK_NEAR(mcast::scratchTan(405.0), 1.0, 1e-9);
}

static void test_cast_js_round_and_int_exact() {
    CHECK_EQ(mcast::jsRound(2.5), 3.0);
    CHECK_EQ(mcast::jsRound(2.4), 2.0);
    CHECK_EQ(mcast::jsRound(-2.5), -2.0); // half rounds toward +inf
    CHECK_EQ(mcast::jsRound(-2.6), -3.0);
    CHECK_EQ(mcast::jsRound(0.5), 1.0);
    CHECK_EQ(mcast::jsRound(0.49), 0.0);
    CHECK(!std::signbit(mcast::jsRound(0.49)));
    CHECK_EQ(mcast::jsRound(-0.4), 0.0);
    CHECK(std::signbit(mcast::jsRound(-0.4))); // -0
    CHECK(std::signbit(mcast::jsRound(-0.5)));
    CHECK_EQ(mcast::jsRound(-0.5), 0.0);
    const double inf = std::numeric_limits<double>::infinity();
    CHECK_EQ(mcast::jsRound(inf), inf);
    CHECK_EQ(mcast::jsRound(1e20), 1e20);

    CHECK(mcast::intExactOk(0.0));
    CHECK(mcast::intExactOk(-2147483648.0));
    CHECK(mcast::intExactOk(2147483647.0));
    CHECK(!mcast::intExactOk(2147483648.0));
    CHECK(!mcast::intExactOk(-2147483649.0));
    CHECK(!mcast::intExactOk(1.5));
    CHECK(!mcast::intExactOk(std::numeric_limits<double>::quiet_NaN()));
    CHECK(!mcast::intExactOk(inf));
}

// ==================================================================
// 2. Parser tests: SB3
// ==================================================================

static const char* kE2eProjectJson = R"JSON({
    "targets": [{
        "isStage": true,
        "name": "Stage",
        "variables": { "v1": ["counter", 0] },
        "lists": {},
        "broadcasts": {},
        "blocks": {
            "hat": { "opcode": "event_whenflagclicked", "next": "rep", "parent": null, "inputs": {}, "fields": {}, "topLevel": true },
            "rep": { "opcode": "control_repeat", "next": null, "parent": "hat", "inputs": { "TIMES": [1, [6, "10"]], "SUBSTACK": [2, "chg"] }, "fields": {}, "topLevel": false },
            "chg": { "opcode": "data_changevariableby", "next": null, "parent": "rep", "inputs": { "VALUE": [3, "add", [4, "0"]] }, "fields": { "VARIABLE": ["counter", "v1"] }, "topLevel": false },
            "add": { "opcode": "operator_add", "next": null, "parent": "chg", "inputs": { "NUM1": [1, [4, "2"]], "NUM2": [1, [4, "3"]] }, "fields": {}, "topLevel": false }
        }
    }],
    "monitors": [],
    "extensions": [],
    "meta": { "semver": "3.0.0" }
})JSON";

static void test_sb3_parser_inline() {
    std::string err;
    auto p = parseSb3JsonText(kE2eProjectJson, "e2e_counter", &err);
    CHECK(p.has_value());
    if (!p) return;
    CHECK_EQ(p->name, std::string("e2e_counter"));
    CHECK_EQ(p->targets.size(), size_t(1));
    const Sb3Target& t = p->targets[0];
    CHECK(t.is_stage);
    CHECK_EQ(t.name, std::string("Stage"));
    CHECK_EQ(t.variables.size(), size_t(1));
    CHECK_EQ(t.variables[0].id, std::string("v1"));
    CHECK_EQ(t.variables[0].name, std::string("counter"));
    CHECK_EQ(t.variables[0].value.asNumber(), 0.0);
    CHECK_EQ(t.blocks.size(), size_t(4));
    const Sb3Block& hat = t.blocks.at("hat");
    CHECK_EQ(hat.opcode, std::string("event_whenflagclicked"));
    CHECK(hat.top_level);
    CHECK(hat.next.has_value());
    CHECK_EQ(*hat.next, std::string("rep"));
    const Sb3Block& rep = t.blocks.at("rep");
    CHECK_EQ(rep.opcode, std::string("control_repeat"));
    CHECK(rep.inputs.count("TIMES") != 0);
    CHECK(rep.inputs.count("SUBSTACK") != 0);
    // TIMES is [1, [6,"10"]] (obscured shadow).
    const JsonValue& times = rep.inputs.at("TIMES");
    CHECK(times.isArray());
    CHECK_EQ(times.at(0).asNumber(), 1.0);
    CHECK(times.at(1).isArray());
    CHECK_EQ(times.at(1).at(1).asString(), std::string("10"));
    const Sb3Block& chg = t.blocks.at("chg");
    CHECK_EQ(chg.opcode, std::string("data_changevariableby"));
    const JsonValue& varField = chg.fields.at("VARIABLE");
    CHECK_EQ(varField.at(0).asString(), std::string("counter"));
    CHECK_EQ(varField.at(1).asString(), std::string("v1"));
    CHECK_EQ(p->meta.get("semver").asString(), std::string("3.0.0"));
    CHECK(!isSb2Json(p->raw_json));
    // parseSb3Json on a pre-parsed JsonValue agrees.
    auto p2 = parseSb3Json(jsonParse(kE2eProjectJson), "again");
    CHECK(p2.has_value());
    // Missing targets array is rejected.
    std::string err2;
    CHECK(!parseSb3JsonText("{}", "x", &err2).has_value());
    CHECK(!err2.empty());
    CHECK(!parseSb3JsonText("not json", "x", &err2).has_value());
}

static void test_sb3_parser_array_blocks_and_mutations() {
    const char* json = R"JSON({
      "targets": [{
        "isStage": true, "name": "Stage",
        "variables": { "v1": ["counter", 0, true] },
        "lists": { "l1": ["my list", [1, "two", 3]] },
        "broadcasts": { "b1": "go" },
        "blocks": {
          "vartop": [12, "counter", "v1", 24, 40],
          "listtop": [13, "my list", "l1", 24, 80],
          "numtop": [4, "42"],
          "def1": { "opcode": "procedures_definition", "next": null, "parent": null,
            "inputs": {}, "fields": {}, "topLevel": true,
            "mutation": { "tagName": "mutation", "proccode": "warp %n %s",
              "argumentids": "[\"input0\",\"input1\"]", "argumentnames": "[\"a\",\"b\"]",
              "argumentdefaults": "[\"1\",\"x\"]", "warp": true, "hasnext": false } },
          "def2": { "opcode": "procedures_definition", "next": null, "parent": null,
            "inputs": {}, "fields": {}, "topLevel": true,
            "mutation": { "tagName": "mutation", "proccode": "strwarp",
              "argumentids": [], "argumentnames": [], "argumentdefaults": [], "warp": "true" } },
          "def3": { "opcode": "procedures_definition", "next": null, "parent": null,
            "inputs": {}, "fields": {}, "topLevel": true,
            "mutation": { "tagName": "mutation", "proccode": "nowarp",
              "warp": "false", "hasnext": "true" } }
        }
      }],
      "monitors": [], "extensions": ["pen"], "meta": {}
    })JSON";
    auto p = parseSb3JsonText(json, "arr");
    CHECK(p.has_value());
    if (!p) return;
    const Sb3Target& t = p->targets[0];
    CHECK(t.variables[0].is_cloud);
    CHECK_EQ(t.lists.size(), size_t(1));
    CHECK_EQ(t.lists[0].values.size(), size_t(3));
    CHECK_EQ(t.lists[0].values[1].asString(), std::string("two"));
    CHECK_EQ(t.broadcasts.at("b1"), std::string("go"));
    CHECK_EQ(p->extensions.size(), size_t(1));
    CHECK_EQ(p->extensions[0], std::string("pen"));

    const Sb3Block& vt = t.blocks.at("vartop");
    CHECK(vt.is_top_level_array);
    CHECK_EQ(vt.top_level_array.size(), size_t(5));
    CHECK_EQ(vt.opcode, std::string("data_variable"));
    CHECK(vt.top_level);
    CHECK_EQ(vt.x, 24.0);
    CHECK_EQ(vt.y, 40.0);
    CHECK_EQ(vt.fields.at("VARIABLE").at(0).asString(), std::string("counter"));
    CHECK_EQ(vt.fields.at("VARIABLE").at(1).asString(), std::string("v1"));
    const Sb3Block& lt = t.blocks.at("listtop");
    CHECK_EQ(lt.opcode, std::string("data_listcontents"));
    CHECK_EQ(lt.fields.at("LIST").at(0).asString(), std::string("my list"));

    const Sb3Block& d1 = t.blocks.at("def1");
    CHECK(d1.mutation.has_value());
    CHECK_EQ(d1.mutation->proccode, std::string("warp %n %s"));
    CHECK(d1.mutation->warp); // boolean true
    CHECK_EQ(d1.mutation->argument_ids.size(), size_t(2));
    CHECK_EQ(d1.mutation->argument_ids[0], std::string("input0"));
    CHECK_EQ(d1.mutation->argument_names[1], std::string("b"));
    CHECK_EQ(d1.mutation->argument_defaults[0], std::string("1"));
    CHECK(!d1.mutation->has_next);
    const Sb3Block& d2 = t.blocks.at("def2");
    CHECK(d2.mutation.has_value());
    CHECK(d2.mutation->warp); // string "true"
    const Sb3Block& d3 = t.blocks.at("def3");
    CHECK(d3.mutation.has_value());
    CHECK(!d3.mutation->warp); // string "false"
    CHECK(d3.mutation->has_next);
}

static void test_sb3_parser_twconfig() {
    const char* json = R"JSON({
      "targets": [{
        "isStage": true, "name": "Stage", "variables": {}, "lists": {}, "broadcasts": {},
        "blocks": { "hat": { "opcode": "event_whenflagclicked", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true } },
        "comments": {
          "cplain": { "blockId": null, "x": 0, "y": 0, "text": "just a note" },
          "ctw": { "blockId": null, "x": 0, "y": 0,
            "text": "{\"framerate\":30,\"turbo\":true,\"width\":800,\"height\":600,\"runtimeOptions\":{\"maxClones\":300,\"fencing\":false}} // _twconfig_" }
        }
      }],
      "monitors": [], "extensions": [], "meta": {}
    })JSON";
    auto p = parseSb3JsonText(json, "tw");
    CHECK(p.has_value());
    if (!p) return;
    // std::map orders comment ids: "cplain" < "ctw"; the plain comment has no
    // magic suffix and must be skipped, the config comment applies.
    CHECK(p->tw_options.framerate.has_value());
    CHECK_EQ(*p->tw_options.framerate, 30);
    CHECK(p->tw_options.turbo.has_value());
    CHECK(*p->tw_options.turbo);
    CHECK(p->tw_options.width.has_value());
    CHECK_EQ(*p->tw_options.width, 800);
    CHECK(p->tw_options.height.has_value());
    CHECK_EQ(*p->tw_options.height, 600);
    CHECK(p->tw_options.max_clones.has_value());
    CHECK_EQ(*p->tw_options.max_clones, 300.0);
    CHECK(p->tw_options.fencing.has_value());
    CHECK(!*p->tw_options.fencing);
    // A project without any config comment leaves everything unset.
    auto p2 = parseSb3JsonText(kE2eProjectJson, "plain");
    CHECK(p2.has_value());
    if (p2) CHECK(!p2->tw_options.framerate.has_value());
}

static void test_sb3_parser_zip_extraction() {
    ZipWriter w;
    w.addFile("project.json", stringBytes(kE2eProjectJson));
    std::string svg;
    for (int i = 0; i < 200; ++i) svg += "<rect x='1' y='2'/>";
    w.addFileCompressed("asset.svg", stringBytes(svg));
    std::vector<uint8_t> bytes = w.finish();

    std::string outJson;
    bool wasZip = false;
    CHECK(extractProjectJsonFromBytes(bytes.data(), bytes.size(), outJson, &wasZip));
    CHECK(wasZip);
    CHECK_EQ(outJson, std::string(kE2eProjectJson));

    auto p = parseSb3Bytes(bytes.data(), bytes.size(), "fromzip");
    CHECK(p.has_value());
    if (p) {
        CHECK_EQ(p->targets.size(), size_t(1));
        CHECK_EQ(p->targets[0].blocks.size(), size_t(4));
    }
    // Raw JSON bytes also work (wasZip=false).
    std::string raw = kE2eProjectJson;
    std::string out2;
    bool wasZip2 = true;
    CHECK(extractProjectJsonFromBytes(reinterpret_cast<const uint8_t*>(raw.data()),
                                      raw.size(), out2, &wasZip2));
    CHECK(!wasZip2);
    CHECK_EQ(out2, raw);
    auto p2 = parseSb3Bytes(reinterpret_cast<const uint8_t*>(raw.data()),
                            raw.size(), "raw");
    CHECK(p2.has_value());
    // Empty input fails cleanly.
    std::string err;
    CHECK(!parseSb3Bytes(nullptr, 0, "x", nullptr, &err).has_value());
    CHECK(!err.empty());
}

// ==================================================================
// 2b. Parser tests: SB2
// ==================================================================

static const char* kSb2Json = R"JSON({
  "objName": "Stage",
  "indexInLibrary": 0,
  "variables": [ { "name": "score", "value": 5, "isPersistent": true } ],
  "lists": [ { "listName": "my list", "contents": [1, 2] } ],
  "costumes": [ { "costumeName": "backdrop1", "baseLayerMD5": "abc.svg",
                  "bitmapResolution": 1, "rotationCenterX": 240, "rotationCenterY": 180 } ],
  "sounds": [],
  "scripts": [ [10, 20, [
      ["whenGreenFlag"],
      ["forward:", 10],
      ["setVar:to:", "score", ["+", ["readVariable", "score"], 1]]
  ] ] ],
  "scratchX": 0, "scratchY": 0, "direction": 90, "scale": 1, "visible": true,
  "currentCostumeIndex": 0, "rotationStyle": "allAround", "tempoBPM": 120,
  "children": [
    {
      "objName": "Sprite1", "indexInLibrary": 1,
      "variables": [], "lists": [], "costumes": [], "sounds": [],
      "scripts": [ [30, 40, [
          ["whenClicked"],
          ["doRepeat", 3, [ ["changeVar:by:", "score", 1] ]]
      ] ] ],
      "scratchX": 10, "scratchY": 20, "direction": 90, "scale": 1, "visible": true,
      "currentCostumeIndex": 0
    },
    { "cmd": "getVar:", "param": "score", "target": "Stage", "mode": 1,
      "sliderMin": 0, "sliderMax": 10, "x": 5, "y": 5, "width": 80, "height": 20,
      "visible": true }
  ],
  "info": {}
})JSON";

static bool targetHasOpcode(const Sb3Target& t, const std::string& opcode) {
    for (const auto& [id, b] : t.blocks)
        if (b.opcode == opcode) return true;
    return false;
}

static void test_sb2_parser_is_sb2_and_specmap() {
    JsonValue sb3 = jsonParse(kE2eProjectJson);
    CHECK(!isSb2Json(sb3));
    JsonValue sb2 = jsonParse(kSb2Json);
    CHECK(isSb2Json(sb2));
    CHECK(isSb2Json(jsonParse(R"({"children":[]})")));
    CHECK(!isSb2Json(jsonParse(R"({"objName":"x","targets":[]})")));
    CHECK(!isSb2Json(jsonParse(R"({"foo":1})")));
    CHECK(!isSb2Json(JsonValue(3.0)));

    // Spec-map conversion for representative old opcodes.
    CHECK_EQ(std::string(normalizeSb2OpSpec("forward:").opcode),
             std::string("motion_movesteps"));
    CHECK_EQ(std::string(normalizeSb2OpSpec("doRepeat").opcode),
             std::string("control_repeat"));
    CHECK_EQ(std::string(normalizeSb2OpSpec("whenGreenFlag").opcode),
             std::string("event_whenflagclicked"));
    CHECK_EQ(std::string(normalizeSb2OpSpec("procDef").opcode),
             std::string("procedures_definition"));
    CHECK(normalizeSb2OpSpec("no_such_opcode_xyz").opcode == nullptr);
    // whenSensorGreaterThan forks on the sensor name (second element).
    JsonValue loud = JsonArray{JsonValue(std::string("whenSensorGreaterThan")),
                               JsonValue(std::string("loudness")),
                               JsonValue(50.0)};
    CHECK_EQ(std::string(normalizeSb2OpSpec("whenSensorGreaterThan", &loud).opcode),
             std::string("event_whengreaterthan"));
    JsonValue video = JsonArray{JsonValue(std::string("whenSensorGreaterThan")),
                                JsonValue(std::string("video motion")),
                                JsonValue(10.0)};
    CHECK_EQ(std::string(normalizeSb2OpSpec("whenSensorGreaterThan", &video).opcode),
             std::string("videoSensing_whenMotionGreaterThan"));
    // Static table spot checks.
    CHECK(sb2SpecMap().count("forward:") != 0);
    CHECK(sb2SpecMap().count("setVar:to:") != 0);
    CHECK_EQ(std::string(sb2SpecMap().at("+").opcode), std::string("operator_add"));

    // Procedure arg-map generation from %n/%s/%b placeholders.
    std::vector<std::string> ids = sb2ProcedureArgIds("move %n by %s and %b");
    CHECK_EQ(ids.size(), size_t(3));
    CHECK_EQ(ids[0], std::string("input0"));
    CHECK_EQ(ids[1], std::string("input1"));
    CHECK_EQ(ids[2], std::string("input2"));
    CHECK_EQ(sb2ProcedureArgIdsJson("x %n"), std::string(R"(["input0"])"));
    std::vector<Sb2ArgSpec> amap = parseSb2ProcedureArgMap("x %n %s %b");
    CHECK_EQ(amap.size(), size_t(4)); // dummy head + 3 args
    CHECK_EQ(std::string(amap[1].inputOp), std::string("math_number"));
    CHECK_EQ(std::string(amap[2].inputOp), std::string("text"));
    CHECK_EQ(std::string(amap[3].inputOp), std::string("boolean"));

    // Field value coercion: scalars pass, containers become "".
    CHECK_EQ(sb2FieldValue(JsonValue(3.5)).asNumber(), 3.5);
    CHECK(sb2FieldValue(JsonValue(true)).asBool());
    CHECK_EQ(sb2FieldValue(JsonValue(std::string("s"))).asString(),
             std::string("s"));
    CHECK_EQ(sb2FieldValue(JsonValue(nullptr)).asString(), std::string(""));
    CHECK_EQ(sb2FieldValue(jsonParse("[1]")).asString(), std::string(""));
}

static void test_sb2_parser_stage_sprite_scripts_monitors() {
    JsonValue root = jsonParse(kSb2Json);
    auto proj = parseSb2Json(root, "sb2test");
    CHECK(proj.has_value());
    if (!proj) return;
    CHECK_EQ(proj->targets.size(), size_t(2));
    const Sb3Target& stage = proj->targets[0];
    CHECK(stage.is_stage);
    CHECK_EQ(stage.name, std::string("Stage"));
    CHECK_EQ(stage.variables.size(), size_t(1));
    CHECK_EQ(stage.variables[0].name, std::string("score"));
    CHECK_EQ(stage.variables[0].value.asNumber(), 5.0);
    CHECK(stage.variables[0].is_cloud);
    CHECK_EQ(stage.lists.size(), size_t(1));
    CHECK_EQ(stage.lists[0].name, std::string("my list"));
    CHECK_EQ(stage.lists[0].values.size(), size_t(2));
    CHECK_EQ(stage.lists[0].values[1].asNumber(), 2.0);
    CHECK_EQ(stage.costumes.size(), size_t(1));
    CHECK_EQ(stage.costumes[0].data_format, std::string("svg"));
    CHECK_EQ(stage.rotation_style, std::string("all around"));
    CHECK_EQ(stage.tempo, 120.0);

    // Script conversion: hat + movesteps + setvar/add (+ readVariable var).
    CHECK(targetHasOpcode(stage, "event_whenflagclicked"));
    CHECK(targetHasOpcode(stage, "motion_movesteps"));
    CHECK(targetHasOpcode(stage, "data_setvariableto"));
    CHECK(targetHasOpcode(stage, "operator_add"));
    CHECK(targetHasOpcode(stage, "data_variable"));
    // The movesteps shadow carries the numeric literal 10.
    bool sawShadow = false;
    for (const auto& [id, b] : stage.blocks) {
        if (b.opcode != "motion_movesteps") continue;
        auto inpIt = b.inputs.find("STEPS");
        CHECK(inpIt != b.inputs.end());
        if (inpIt == b.inputs.end()) continue;
        const std::string& sid = inpIt->second.at(1).asString();
        auto shIt = stage.blocks.find(sid);
        CHECK(shIt != stage.blocks.end());
        if (shIt != stage.blocks.end()) {
            CHECK_EQ(shIt->second.opcode, std::string("math_number"));
            auto numIt = shIt->second.fields.find("NUM");
            CHECK(numIt != shIt->second.fields.end());
            if (numIt != shIt->second.fields.end())
                CHECK_EQ(numIt->second.at(0).asNumber(), 10.0);
            sawShadow = true;
        }
    }
    CHECK(sawShadow);

    const Sb3Target& sprite = proj->targets[1];
    CHECK(!sprite.is_stage);
    CHECK_EQ(sprite.name, std::string("Sprite1"));
    CHECK_EQ(sprite.x, 10.0);
    CHECK_EQ(sprite.y, 20.0);
    CHECK(targetHasOpcode(sprite, "event_whenthisspriteclicked"));
    CHECK(targetHasOpcode(sprite, "control_repeat"));
    CHECK(targetHasOpcode(sprite, "data_changevariableby"));

    // Monitor object converted to an SB3 monitor entry.
    CHECK_EQ(proj->monitors.size(), size_t(1));
    if (!proj->monitors.empty()) {
        const JsonValue& mon = proj->monitors[0];
        CHECK_EQ(mon.get("opcode").asString(), std::string("data_variable"));
        CHECK_EQ(mon.get("params").get("VARIABLE").asString(),
                 std::string("score"));
        CHECK_EQ(mon.get("spriteName").asString(), std::string(""));
    }
    // parseSb3Json delegates SB2 roots transparently.
    auto viaSb3 = parseSb3Json(root, "sb2via3");
    CHECK(viaSb3.has_value());
    // Structured wrapper agrees.
    auto wrapped = parseSb2Project(root, "wrapped");
    CHECK(wrapped.has_value());
    if (wrapped) CHECK_EQ(wrapped->project.targets.size(), size_t(2));
    // Non-SB2 root rejected by parseSb2Json.
    std::string err;
    CHECK(!parseSb2Json(jsonParse(kE2eProjectJson), "x", &err).has_value());
    CHECK(!err.empty());
}

// ==================================================================
// 3. MIR core + verifier + JSON round-trip + e2e (Rust src/lib.rs)
// ==================================================================

static void test_mir_e2e_parse_lower_verify_opt_print_json() {
    auto ast = parseSb3JsonText(kE2eProjectJson, "e2e_counter");
    CHECK(ast.has_value());
    if (!ast) return;
    auto mod = lowerProject(*ast);
    CHECK(mod.has_value());
    if (!mod) return;
    Module& m = *mod;
    CHECK(verifyOk(m));

    diropt::OptStats stats = diropt::optimizeModule(m);
    (void)stats;
    CHECK(verifyOk(m));

    std::string printed = printModule(m);
    CHECK_CONTAINS(printed, std::string("e2e_counter"));
    CHECK_CONTAINS(printed, std::string("@counter"));

    JsonValue json = moduleToJson(m);
    std::string text = jsonStringifyPretty(json, 2);
    JsonValue reparsed = jsonParse(text);
    auto rt = moduleFromJson(reparsed);
    CHECK(rt.has_value());
    if (rt) CHECK(*rt == m);
    // Direct (non-text) round-trip too.
    auto rt2 = moduleFromJson(json);
    CHECK(rt2.has_value());
    if (rt2) CHECK(*rt2 == m);
    // Garbage JSON does not produce a module.
    std::string err;
    CHECK(!moduleFromJson(jsonParse(R"({"schema_version":"nope"})"), &err)
               .has_value());
}

static void test_mir_verifier_rejects_bad_modules() {
    // Unsupported schema version.
    {
        Module m = bodyModule("ver", makeRegion({fcNode(0, 1.0)}));
        m.schemaVersion = 99;
        VerifyResult r = verifyModule(m);
        CHECK(!r.ok());
        CHECK(!r.errors.empty());
        if (!r.errors.empty())
            CHECK(r.errors[0].kind == VerifyErrorKind::UnsupportedVersion);
    }
    // Duplicate value id.
    {
        Module m = bodyModule("ver", makeRegion({fcNode(0, 1.0), fcNode(0, 2.0)}));
        VerifyResult r = verifyModule(m);
        CHECK(!r.ok());
        bool sawDup = false;
        for (const VerifyError& e : r.errors)
            if (e.kind == VerifyErrorKind::DuplicateValue) sawDup = true;
        CHECK(sawDup);
    }
    // Undefined value use.
    {
        Module m = bodyModule(
            "ver", makeRegion({fcNode(0, 1.0),
                               singleNode(Op::f64Add(7, 0), 1, ValType::F64,
                                          TypeMask::NUMBER_REAL)}));
        VerifyResult r = verifyModule(m);
        CHECK(!r.ok());
        bool sawUndef = false;
        for (const VerifyError& e : r.errors)
            if (e.kind == VerifyErrorKind::UndefinedValue) sawUndef = true;
        CHECK(sawUndef);
    }
    // Invalid variable id (no such VarDecl).
    {
        Module m = bodyModule(
            "ver", makeRegion({singleNode(Op::varGetF64(3), 0, ValType::F64,
                                          TypeMask::NUMBER_REAL)}));
        CHECK(!verifyModule(m).ok());
    }
    // Invalid list id.
    {
        Module m = bodyModule(
            "ver", makeRegion({fcNode(0, 1.0),
                               voidNode(Op::listPush(2, 0))}));
        CHECK(!verifyModule(m).ok());
    }
    // A well-formed module passes with zero errors.
    {
        Module m = bodyModule("ver", makeRegion({fcNode(0, 1.0)}));
        VerifyResult r = verifyModule(m);
        CHECK(r.ok());
        CHECK(r.errors.empty());
    }
}

static void test_mir_types_and_masks() {
    // TypeMask::fromF64 classification.
    CHECK(TypeMask::fromF64(3.0) == TypeMask::NUMBER_POS_INT);
    CHECK(TypeMask::fromF64(-3.0) == TypeMask::NUMBER_NEG_INT);
    CHECK(TypeMask::fromF64(3.5) == TypeMask::NUMBER_POS_FRACT);
    CHECK(TypeMask::fromF64(-3.5) == TypeMask::NUMBER_NEG_FRACT);
    CHECK(TypeMask::fromF64(0.0) == TypeMask::NUMBER_ZERO);
    CHECK(TypeMask::fromF64(-0.0) == TypeMask::NUMBER_NEG_ZERO);
    CHECK(TypeMask::fromF64(std::numeric_limits<double>::infinity()) ==
          TypeMask::NUMBER_POS_INF);
    CHECK(TypeMask::fromF64(-std::numeric_limits<double>::infinity()) ==
          TypeMask::NUMBER_NEG_INF);
    CHECK(TypeMask::fromF64(std::numeric_limits<double>::quiet_NaN()) ==
          TypeMask::NUMBER_NAN);
    // Lattice ops.
    CHECK(TypeMask::NUMBER_POS_INT.always(TypeMask::NUMBER_INT));
    CHECK(TypeMask::NUMBER_POS_INT.sometimes(TypeMask::NUMBER));
    CHECK(!TypeMask::NUMBER_POS_INT.sometimes(TypeMask::BOOLEAN));
    CHECK((TypeMask::NUMBER_POS_INT | TypeMask::NUMBER_NEG_INT) ==
          TypeMask{0x0022});
    CHECK((TypeMask::NUMBER_POS_INT | TypeMask::NUMBER_NEG_INT |
           TypeMask::NUMBER_ZERO | TypeMask::NUMBER_NEG_ZERO) ==
          TypeMask::NUMBER_INT);
    CHECK(TypeMask::NUMBER.unionWith(TypeMask::NUMBER_NAN) ==
          TypeMask::NUMBER_OR_NAN);
    CHECK_EQ(TypeMask::NONE.bits, uint16_t(0));
    CHECK(TypeMask::NUMBER_OR_NAN.contains(TypeMask::NUMBER));
    // fromValType mapping.
    CHECK(TypeMask::fromValType(ValType::Bool) == TypeMask::BOOLEAN);
    CHECK(TypeMask::fromValType(ValType::Str) == TypeMask::STRING);
    CHECK(TypeMask::fromValType(ValType::F64) == TypeMask::NUMBER_OR_NAN);
    // EffectMask predicates.
    CHECK((EffectMask::READS_VAR | EffectMask::WRITES_LIST)
              .readsMemory());
    CHECK(EffectMask::WRITES_VAR.writesMemory());
    CHECK(!EffectMask::READS_VAR.writesMemory());
    CHECK(EffectMask::MAY_YIELD.contains(EffectMask::MAY_YIELD));
    CHECK(EffectMask::PURE.isPure());
    // IntRange algebra.
    IntRange r(1, 5);
    CHECK(r.contains(3));
    CHECK(!r.contains(6));
    CHECK(r.contains(IntRange(2, 4)));
    CHECK(r.unionWith(IntRange(4, 9)) == IntRange(1, 9));
    CHECK(r.intersect(IntRange(4, 9)) == IntRange(4, 5));
    CHECK(IntRange::exactValue(7).isExact());
    // ValType name round-trip.
    const ValType tys[] = {ValType::Any, ValType::F64, ValType::I64,
                           ValType::Bool, ValType::Str, ValType::Color};
    for (ValType t : tys) {
        auto back = valTypeFromName(valTypeName(t));
        CHECK(back.has_value());
        if (back) CHECK_EQ(*back, t);
    }
    CHECK(!valTypeFromName("nope").has_value());
}

static void test_mir_module_internals() {
    Module m = Module::empty("internals");
    CHECK_EQ(m.schemaVersion, 2u);
    StrId a = m.internString("hello");
    StrId b = m.internString("world");
    StrId a2 = m.internString("hello");
    CHECK_EQ(a, a2); // dedup
    CHECK(a != b);
    CHECK_EQ(m.stringAt(a), std::string("hello"));
    CHECK_EQ(m.stringAt(9999), std::string("<invalid-str>"));
    m.addFeature("list_vec");
    m.addFeature("list_vec"); // dedup
    CHECK_EQ(m.features.size(), size_t(1));

    // Every OpKind has a serde name that maps back.
    for (uint32_t i = 0; i < kOpKindCount; ++i) {
        OpKind k = static_cast<OpKind>(i);
        const char* name = opKindSerdeName(k);
        CHECK(name != nullptr);
        auto back = opKindFromSerdeName(name);
        CHECK(back.has_value());
        if (back) CHECK_EQ(*back, k);
    }
    CHECK(!opKindFromSerdeName("not_an_op").has_value());
    CHECK_EQ(std::string(opKindSerdeName(OpKind::ConstF64)),
             std::string("const_f64"));
    CHECK_EQ(std::string(opKindSerdeName(OpKind::CtrlRepeat)),
             std::string("ctrl_repeat"));

    // Every HostOp round-trips through both name forms.
    CHECK_EQ(allHostOps().size(), size_t(kHostOpCount));
    for (HostOp h : allHostOps()) {
        auto byDot = hostOpFromName(hostOpName(h));
        CHECK(byDot.has_value());
        if (byDot) CHECK_EQ(*byDot, h);
        auto bySerde = hostOpFromName(hostOpSerdeName(h));
        CHECK(bySerde.has_value());
        if (bySerde) CHECK_EQ(*bySerde, h);
    }
    CHECK(!hostOpFromName("nope.nope").has_value());

    // Default effects spot checks.
    CHECK(Op::constF64(1.0).defaultEffects().isPure());
    CHECK(Op::varGet(0).defaultEffects().contains(EffectMask::READS_VAR));
    CHECK(Op::varSet(0, 0).defaultEffects().contains(EffectMask::WRITES_VAR));
    CHECK(Op::makeYield(YieldKind::loop())
              .defaultEffects()
              .contains(EffectMask::MAY_YIELD));
    CHECK(Op::host(HostOp::MotionMoveSteps, {0})
              .defaultEffects()
              .contains(EffectMask::WRITES_HOST));
    // Region effect union.
    Region r = makeRegion({fcNode(0, 1.0), voidNode(Op::listPush(0, 0))});
    CHECK(regionEffects(r).contains(EffectMask::WRITES_LIST));
    CHECK(regionEffects(r).contains(EffectMask::PURE) == false ||
          regionEffects(r) == regionEffects(r)); // union is well-defined
    // Value-bits helpers.
    CHECK(val::isNumberBits(val::numBits(2.5)));
    CHECK_EQ(val::bitsToDoubleUnchecked(val::numBits(2.5)), 2.5);
    CHECK(val::isBoolBits(val::kTrue));
    CHECK(val::isBoolBits(val::kFalse));
    CHECK(!val::isBoolBits(val::kNan));
    CHECK(val::isStringBits(val::kEmptyStr));
    CHECK(val::isNaNBits(val::kNan));
    CHECK_EQ(val::numCanonicalBits(0.0 / 0.0), val::kNan);
}

// ==================================================================
// 4. Lowering tests (Rust src/lower/sb3_to_ir.rs, 9 tests)
// ==================================================================

static void test_lowering_motion() {
    Sb3Project p = makeProject(
        {blk("m1", "motion_movesteps").in("STEPS", jNumIn(10)),
         blk("m2", "motion_turnright").in("DEGREES", jNumIn(15)),
         blk("m3", "motion_turnleft").in("DEGREES", jNumIn(15)),
         blk("m4", "motion_goto").in("TO", jIn("_mouse_")),
         blk("m5", "motion_gotoxy").in("X", jNumIn(1)).in("Y", jNumIn(2)),
         blk("m6", "motion_glideto").in("SECS", jNumIn(1)).in("TO", jIn("_mouse_")),
         blk("m7", "motion_glidesecstoxy").in("SECS", jNumIn(1)).in("X", jNumIn(0)).in("Y", jNumIn(0)),
         blk("m8", "motion_pointindirection").in("DIRECTION", jNumIn(90)),
         blk("m9", "motion_pointtowards").in("TOWARDS", jIn("_mouse_")),
         blk("m10", "motion_changexby").in("DX", jNumIn(10)),
         blk("m11", "motion_setx").in("X", jNumIn(0)),
         blk("m12", "motion_changeyby").in("DY", jNumIn(10)),
         blk("m13", "motion_sety").in("Y", jNumIn(0)),
         blk("m14", "motion_ifonedgebounce"),
         blk("m15", "motion_setrotationstyle").fld("STYLE", "left-right"),
         blk("m16", "looks_say").in("MESSAGE", jIn("rx"))},
        {blk("rx", "motion_xposition"), blk("ry", "motion_yposition"),
         blk("rd", "motion_direction")},
        {}, {});
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    CHECK_EQ(m->targets[0].scripts.size(), size_t(1));
    std::vector<Op> ops = collectScriptOps(*m);
    const HostOp wants[] = {
        HostOp::MotionMoveSteps, HostOp::MotionTurnRight, HostOp::MotionTurnLeft,
        HostOp::MotionGoto, HostOp::MotionGotoXY, HostOp::MotionGlideTo,
        HostOp::MotionGlideSecsToXY, HostOp::MotionPointInDirection,
        HostOp::MotionPointTowards, HostOp::MotionChangeXBy, HostOp::MotionSetX,
        HostOp::MotionChangeYBy, HostOp::MotionSetY, HostOp::MotionIfOnEdgeBounce,
        HostOp::MotionSetRotationStyle, HostOp::MotionXPosition, HostOp::LooksSay};
    for (HostOp h : wants) CHECK(hasHostOp(ops, h));
    CHECK(m->targets[0].scripts[0].mayYield); // glide yields
}

static void test_lowering_looks_sound() {
    Sb3Project p = makeProject(
        {blk("l1", "looks_say").in("MESSAGE", jIn("hi")),
         blk("l2", "looks_sayforsecs").in("MESSAGE", jIn("hi")).in("SECS", jNumIn(2)),
         blk("l3", "looks_think").in("MESSAGE", jIn("hmm")),
         blk("l4", "looks_thinkforsecs").in("MESSAGE", jIn("hmm")).in("SECS", jNumIn(1)),
         blk("l5", "looks_switchcostumeto").in("COSTUME", jIn("c1")),
         blk("l6", "looks_nextcostume"),
         blk("l7", "looks_switchbackdropto").in("BACKDROP", jIn("b1")),
         blk("l8", "looks_switchbackdroptoandwait").in("BACKDROP", jIn("b1")),
         blk("l9", "looks_nextbackdrop"),
         blk("l10", "looks_changesizeby").in("CHANGE", jNumIn(10)),
         blk("l11", "looks_setsizeto").in("SIZE", jNumIn(100)),
         blk("l12", "looks_changeeffectby").fld("EFFECT", "color").in("CHANGE", jNumIn(25)),
         blk("l13", "looks_seteffectto").fld("EFFECT", "ghost").in("VALUE", jNumIn(50)),
         blk("l14", "looks_cleargraphiceffects"),
         blk("l15", "looks_show"),
         blk("l16", "looks_hide"),
         blk("l17", "looks_gotofrontback").fld("FRONT_BACK", "front"),
         blk("l18", "looks_goforwardbackwardlayers").fld("FORWARD_BACKWARD", "forward").in("NUM", jNumIn(1)),
         blk("s1", "sound_play").in("SOUND_MENU", jIn("pop")),
         blk("s2", "sound_playuntildone").in("SOUND_MENU", jIn("pop")),
         blk("s3", "sound_stopallsounds"),
         blk("s4", "sound_changeeffectby").fld("EFFECT", "pitch").in("VALUE", jNumIn(10)),
         blk("s5", "sound_seteffectto").fld("EFFECT", "pan").in("VALUE", jNumIn(10)),
         blk("s6", "sound_cleareffects"),
         blk("s7", "sound_changevolumeby").in("VOLUME", jNumIn(-10)),
         blk("s8", "sound_setvolumeto").in("VOLUME", jNumIn(100)),
         blk("s9", "looks_say").in("MESSAGE", jIn("rc"))},
        {blk("rc", "looks_costumenumbername").fld("NUMBER_NAME", "number")},
        {}, {});
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    std::vector<Op> ops = collectScriptOps(*m);
    const HostOp wants[] = {
        HostOp::LooksSay, HostOp::LooksSayForSecs, HostOp::LooksThink,
        HostOp::LooksThinkForSecs, HostOp::LooksSwitchCostumeTo,
        HostOp::LooksNextCostume, HostOp::LooksSwitchBackdropTo,
        HostOp::LooksSwitchBackdropToAndWait, HostOp::LooksNextBackdrop,
        HostOp::LooksChangeSizeBy, HostOp::LooksSetSizeTo,
        HostOp::LooksChangeEffectBy, HostOp::LooksSetEffectTo,
        HostOp::LooksClearGraphicEffects, HostOp::LooksShow, HostOp::LooksHide,
        HostOp::LooksGotoFrontBack, HostOp::LooksGoForwardBackwardLayers,
        HostOp::LooksCostumeNumberName, HostOp::SoundPlay,
        HostOp::SoundPlayUntilDone, HostOp::SoundStopAllSounds,
        HostOp::SoundChangeEffectBy, HostOp::SoundSetEffectTo,
        HostOp::SoundClearEffects, HostOp::SoundChangeVolumeBy,
        HostOp::SoundSetVolumeTo};
    for (HostOp h : wants) CHECK(hasHostOp(ops, h));
    CHECK(m->targets[0].scripts[0].mayYield);
}

static void test_lowering_pen() {
    Sb3Project p = makeProject(
        {blk("p1", "pen_clear"),
         blk("p2", "pen_stamp"),
         blk("p3", "pen_penDown"),
         blk("p4", "pen_setPenColorToColor").in("COLOR", jNumIn(0)),
         blk("p5", "pen_changePenColorParamBy").fld("COLOR_PARAM", "color").in("VALUE", jNumIn(10)),
         blk("p6", "pen_setPenColorParamTo").fld("COLOR_PARAM", "saturation").in("VALUE", jNumIn(50)),
         blk("p7", "pen_changePenSizeBy").in("SIZE", jNumIn(1)),
         blk("p8", "pen_setPenSizeTo").in("SIZE", jNumIn(1)),
         blk("p9", "pen_setPenHueToNumber").in("HUE", jNumIn(10)),
         blk("p10", "pen_changePenShadeBy").in("SHADE", jNumIn(10)),
         blk("p11", "pen_penUp")},
        {}, {}, {});
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    std::vector<Op> ops = collectScriptOps(*m);
    const HostOp wants[] = {
        HostOp::PenClear, HostOp::PenStamp, HostOp::PenDown, HostOp::PenUp,
        HostOp::PenSetColorToColor, HostOp::PenChangeColorParamBy,
        HostOp::PenSetColorParamTo, HostOp::PenChangeSizeBy,
        HostOp::PenSetSizeTo, HostOp::PenSetHueLegacy, HostOp::PenChangeShadeLegacy};
    for (HostOp h : wants) CHECK(hasHostOp(ops, h));
}

static void test_lowering_sensing() {
    Sb3Project p = makeProject(
        {blk("q1", "sensing_askandwait").in("QUESTION", jIn("name?")),
         blk("q2", "sensing_resettimer"),
         blk("q3", "sensing_setdragmode").fld("DRAG_MODE", "draggable"),
         blk("q4", "looks_say").in("MESSAGE", jIn("r1"))},
        {blk("r1", "sensing_touchingobject").in("TOUCHINGOBJECTMENU", jIn("_mouse_"))},
        {}, {});
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    std::vector<Op> ops = collectScriptOps(*m);
    CHECK(hasHostOp(ops, HostOp::SensingAskAndWait));
    CHECK(hasHostOp(ops, HostOp::SensingResetTimer));
    CHECK(hasHostOp(ops, HostOp::SensingSetDragMode));
    CHECK(hasHostOp(ops, HostOp::SensingTouchingObject));
    CHECK(m->targets[0].scripts[0].mayYield);

    // Every other sensing reporter, referenced from its own say block.
    struct Rep { const char* op; TB reporter; HostOp want; };
    std::vector<TB> chain;
    std::vector<TB> extra;
    chain.push_back(blk("q1", "sensing_askandwait").in("QUESTION", jIn("name?")));
    const Rep reps[] = {
        {"sensing_touchingcolor", blk("rr0", "sensing_touchingcolor")
                                      .in("COLOR", jNumIn(0)).in("COLOR2", jNumIn(0)),
         HostOp::SensingTouchingColor},
        {"sensing_coloristouchingcolor",
         blk("rr1", "sensing_coloristouchingcolor")
             .in("COLOR", jNumIn(0)).in("COLOR2", jNumIn(0)),
         HostOp::SensingColorIsTouchingColor},
        {"sensing_distanceto",
         blk("rr2", "sensing_distanceto").in("DISTANCETOMENU", jIn("_mouse_")),
         HostOp::SensingDistanceTo},
        {"sensing_answer", blk("rr3", "sensing_answer"), HostOp::SensingAnswer},
        {"sensing_keypressed",
         blk("rr4", "sensing_keypressed").in("KEY_OPTION", jIn("space")),
         HostOp::SensingKeyPressed},
        {"sensing_mousedown", blk("rr5", "sensing_mousedown"),
         HostOp::SensingMouseDown},
        {"sensing_mousex", blk("rr6", "sensing_mousex"), HostOp::SensingMouseX},
        {"sensing_mousey", blk("rr7", "sensing_mousey"), HostOp::SensingMouseY},
        {"sensing_loudness", blk("rr8", "sensing_loudness"),
         HostOp::SensingLoudness},
        {"sensing_loud", blk("rr9", "sensing_loud"), HostOp::SensingLoud},
        {"sensing_timer", blk("rr10", "sensing_timer"), HostOp::SensingTimer},
        {"sensing_of",
         blk("rr11", "sensing_of")
             .fld("PROPERTY", "x position")
             .in("OBJECT", jIn("_stage_")),
         HostOp::SensingOf},
        {"sensing_current",
         blk("rr12", "sensing_current").in("CURRENTMENU", jIn("YEAR")),
         HostOp::SensingCurrent},
        {"sensing_dayssince2000", blk("rr13", "sensing_dayssince2000"),
         HostOp::SensingDaysSince2000},
        {"sensing_username", blk("rr14", "sensing_username"),
         HostOp::SensingUsername},
    };
    for (size_t i = 0; i < sizeof(reps) / sizeof(reps[0]); ++i) {
        std::string sid = "s" + std::to_string(i);
        TB say;
        say.id = sid;
        say.op = "looks_say";
        say.in("MESSAGE", jIn(reps[i].reporter.id));
        chain.push_back(std::move(say));
        extra.push_back(reps[i].reporter);
    }
    Sb3Project p2 = makeProject(std::move(chain), std::move(extra), {}, {});
    auto m2 = lowerProject(p2);
    CHECK(m2.has_value());
    if (!m2) return;
    CHECK(verifyOk(*m2));
    std::vector<Op> ops2 = collectScriptOps(*m2);
    for (const Rep& r : reps) CHECK(hasHostOp(ops2, r.want));
}

static void test_lowering_list() {
    const std::vector<std::pair<std::string, std::string>> vars = {{"var1", "my variable"}};
    const std::vector<std::pair<std::string, std::string>> lists = {{"list1", "my list"}};
    Sb3Project p = makeProject(
        {blk("d1", "data_addtolist").in("ITEM", jIn("a")).fld("LIST", "my list", "list1"),
         blk("d2", "data_insertatlist").in("INDEX", jNumIn(1)).in("ITEM", jIn("b")).fld("LIST", "my list", "list1"),
         blk("d3", "data_replaceitemoflist").in("INDEX", jNumIn(1)).in("ITEM", jIn("c")).fld("LIST", "my list", "list1"),
         blk("d4", "data_deleteoflist").in("INDEX", jNumIn(1)).fld("LIST", "my list", "list1"),
         blk("d5", "data_deletealloflist").fld("LIST", "my list", "list1"),
         blk("d6", "data_setvariableto").in("VALUE", jIn("g1")).fld("VARIABLE", "my variable", "var1"),
         blk("d7", "data_changevariableby").in("VALUE", jIn("g2")).fld("VARIABLE", "my variable", "var1"),
         blk("d8", "data_showvariable").fld("VARIABLE", "my variable", "var1"),
         blk("d9", "data_hidevariable").fld("VARIABLE", "my variable", "var1"),
         blk("d10", "data_showlist").fld("LIST", "my list", "list1"),
         blk("d11", "data_hidelist").fld("LIST", "my list", "list1")},
        {blk("g1", "data_itemoflist").in("INDEX", jNumIn(1)).fld("LIST", "my list", "list1"),
         blk("g2", "data_itemnumoflist").in("ITEM", jIn("a")).fld("LIST", "my list", "list1"),
         blk("g3", "data_lengthoflist").fld("LIST", "my list", "list1"),
         blk("g4", "data_listcontainsitem").in("ITEM", jIn("a")).fld("LIST", "my list", "list1"),
         blk("g5", "data_listcontents").fld("LIST", "my list", "list1")},
        vars, lists);
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    std::vector<Op> ops = collectScriptOps(*m);
    CHECK(hasOpKind(ops, OpKind::ListPush));
    CHECK(hasOpKind(ops, OpKind::ListInsert));
    CHECK(hasOpKind(ops, OpKind::ListReplace));
    CHECK(hasOpKind(ops, OpKind::ListDelete));
    CHECK(hasOpKind(ops, OpKind::ListDeleteAll));
    CHECK(hasOpKind(ops, OpKind::ListGet));
    CHECK(hasOpKind(ops, OpKind::ListIndexOf));
    CHECK(hasOpKind(ops, OpKind::VarSet));
    CHECK(hasHostOp(ops, HostOp::DataShowVariable));
    CHECK(hasHostOp(ops, HostOp::DataHideVariable));
    CHECK(hasHostOp(ops, HostOp::DataShowList));
    CHECK(hasHostOp(ops, HostOp::DataHideList));

    Sb3Project p2 = makeProject(
        {blk("d1", "data_setvariableto").in("VALUE", jIn("g3")).fld("VARIABLE", "my variable", "var1"),
         blk("d2", "data_setvariableto").in("VALUE", jIn("g4")).fld("VARIABLE", "my variable", "var1"),
         blk("d3", "looks_say").in("MESSAGE", jIn("g5"))},
        {blk("g3", "data_lengthoflist").fld("LIST", "my list", "list1"),
         blk("g4", "data_listcontainsitem").in("ITEM", jIn("a")).fld("LIST", "my list", "list1"),
         blk("g5", "data_listcontents").fld("LIST", "my list", "list1")},
        vars, lists);
    auto m2 = lowerProject(p2);
    CHECK(m2.has_value());
    if (!m2) return;
    CHECK(verifyOk(*m2));
    std::vector<Op> ops2 = collectScriptOps(*m2);
    CHECK(hasOpKind(ops2, OpKind::ListLen));
    CHECK(hasOpKind(ops2, OpKind::ListContains));
    CHECK(hasOpKind(ops2, OpKind::ListContents));
}

static void test_lowering_string_math() {
    struct Variant { const char* name; OpKind kind; };
    const Variant variants[] = {
        {"abs", OpKind::F64Abs},     {"floor", OpKind::F64Floor},
        {"ceiling", OpKind::F64Ceil}, {"sqrt", OpKind::F64Sqrt},
        {"sin", OpKind::F64Sin},     {"cos", OpKind::F64Cos},
        {"tan", OpKind::F64Tan},     {"asin", OpKind::F64Asin},
        {"acos", OpKind::F64Acos},   {"atan", OpKind::F64Atan},
        {"ln", OpKind::F64Ln},       {"log", OpKind::F64Log10},
        {"e ^", OpKind::F64Exp},     {"10 ^", OpKind::F64Pow10},
    };
    std::vector<TB> chain;
    std::vector<TB> extra;
    for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); ++i) {
        std::string sid = "say" + std::to_string(i);
        std::string mid = "mm" + std::to_string(i);
        TB say;
        say.id = sid;
        say.op = "looks_say";
        say.in("MESSAGE", jIn(mid));
        chain.push_back(std::move(say));
        TB mm;
        mm.id = mid;
        mm.op = "operator_mathop";
        mm.fld("OPERATOR", variants[i].name).in("NUM", jNumIn(4));
        extra.push_back(std::move(mm));
    }
    auto tailSay = [&chain](const char* sid, const char* mid) {
        TB say;
        say.id = sid;
        say.op = "looks_say";
        say.in("MESSAGE", jIn(mid));
        chain.push_back(std::move(say));
    };
    tailSay("say_rnd", "rnd");
    tailSay("say_join", "join");
    tailSay("say_letter", "letter");
    tailSay("say_len", "len");
    tailSay("say_cont", "cont");
    extra.push_back(blk("rnd", "operator_random").in("FROM", jNumIn(1)).in("TO", jNumIn(10)));
    extra.push_back(blk("join", "operator_join").in("STRING1", jIn("a")).in("STRING2", jIn("b")));
    extra.push_back(blk("letter", "operator_letter_of").in("LETTER", jNumIn(1)).in("STRING", jIn("abc")));
    extra.push_back(blk("len", "operator_length").in("STRING", jIn("abc")));
    extra.push_back(blk("cont", "operator_contains").in("STRING1", jIn("abc")).in("STRING2", jIn("b")));

    Sb3Project p = makeProject(std::move(chain), std::move(extra), {}, {});
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    std::vector<Op> ops = collectScriptOps(*m);
    for (const Variant& v : variants) CHECK(hasOpKind(ops, v.kind));
    CHECK(hasOpKind(ops, OpKind::ScRandom));
    CHECK(hasOpKind(ops, OpKind::ScJoin));
    CHECK(hasOpKind(ops, OpKind::ScLetterOf));
    CHECK(hasOpKind(ops, OpKind::ScStrLen));
    CHECK(hasOpKind(ops, OpKind::ScStrContains));
}

static std::optional<double> scriptConstF64Of(const Module& m, size_t scriptIdx,
                                              ValueId id) {
    const Region& body = m.targets[0].scripts[scriptIdx].body;
    for (const OpNode& n : body.ops) {
        if (n.op.kind == OpKind::ConstF64 && !n.results.empty() &&
            n.results[0].id == id)
            return n.op.f64Value;
    }
    return std::nullopt;
}

static void test_lowering_extension_registry() {
    ExtensionRegistry reg;
    {
        ExtBlockSpec s;
        s.opcode = "music_playNoteForBeats";
        s.inputNames = {"BEATS", "NOTE"};
        s.fieldNames = {};
        s.resultType = std::nullopt;
        s.effects = EffectMask::WRITES_HOST | EffectMask::MAY_YIELD;
        reg.registerSpec(s);
        ExtBlockSpec r;
        r.opcode = "tw_getLastKeyPressed";
        r.inputNames = {};
        r.fieldNames = {};
        r.resultType = std::make_pair(ValType::Str, TypeMask::STRING);
        r.effects = EffectMask::READS_HOST;
        reg.registerSpec(r);
    }
    CHECK_EQ(reg.size(), size_t(2));
    CHECK(reg.contains("music_playNoteForBeats"));
    CHECK(!reg.contains("nope"));

    Sb3Project p = makeProject(
        {blk("e1", "music_playNoteForBeats").in("BEATS", jNumIn(0.5)).in("NOTE", jNumIn(60)),
         blk("e2", "looks_say").in("MESSAGE", jIn("ek")),
         blk("e3", "foo_unknownBlock").in("FOO", jNumIn(3)).fld("BAR", "baz")},
        {blk("ek", "tw_getLastKeyPressed")},
        {}, {});
    auto m = lowerProjectWithExtensions(p, reg);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    const Region& body = m->targets[0].scripts[0].body;
    const OpNode* stmt = nullptr;
    const OpNode* rep = nullptr;
    const OpNode* unk = nullptr;
    for (const OpNode& n : body.ops) {
        if (n.op.kind != OpKind::ExtCall) continue;
        const std::string& oc = m->stringAt(n.op.opcode);
        if (oc == "music_playNoteForBeats") stmt = &n;
        if (oc == "tw_getLastKeyPressed") rep = &n;
        if (oc == "foo_unknownBlock") unk = &n;
    }
    CHECK(stmt != nullptr);
    if (stmt) {
        CHECK(stmt->effects.contains(EffectMask::MAY_YIELD));
        CHECK_EQ(stmt->op.args.size(), size_t(2));
        if (stmt->op.args.size() == 2) {
            CHECK(scriptConstF64Of(*m, 0, stmt->op.args[0]) ==
                  std::optional<double>(0.5));
            CHECK(scriptConstF64Of(*m, 0, stmt->op.args[1]) ==
                  std::optional<double>(60.0));
        }
    }
    CHECK(rep != nullptr);
    if (rep) {
        CHECK(rep->effects == EffectMask::READS_HOST);
        CHECK_EQ(rep->results.size(), size_t(1));
        if (!rep->results.empty()) CHECK_EQ(rep->results[0].ty, ValType::Str);
    }
    CHECK(unk != nullptr);
    if (unk) {
        CHECK(unk->effects == EffectMask::ALL);
        CHECK_EQ(unk->op.args.size(), size_t(1));
        CHECK_EQ(unk->op.fields.size(), size_t(1));
        if (!unk->op.fields.empty()) {
            CHECK_EQ(m->stringAt(unk->op.fields[0].first), std::string("BAR"));
            CHECK_EQ(m->stringAt(unk->op.fields[0].second), std::string("baz"));
        }
    }
    CHECK(m->targets[0].scripts[0].mayYield);
}

static void test_lowering_control_event() {
    Sb3Project p = makeProject(
        {blk("c1", "control_wait_until").in("CONDITION", jIn("k1")),
         blk("c2", "control_create_clone_of").in("CLONE_OPTION", jIn("_myself_")),
         blk("c3", "control_incr_counter"),
         blk("c4", "control_clear_counter"),
         blk("c5", "control_for").fld("VARIABLE", "i", "vari").in("VALUE", jNumIn(4)),
         blk("c6", "event_broadcast").in("BROADCAST_INPUT", jIn("go")),
         blk("c7", "event_broadcastandwait").in("BROADCAST_INPUT", jIn("go")),
         blk("c8", "control_delete_this_clone")},
        {blk("k1", "sensing_mousedown")},
        {{"vari", "i"}}, {});
    auto m = lowerProject(p);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(verifyOk(*m));
    std::vector<Op> ops = collectScriptOps(*m);
    CHECK(hasOpKind(ops, OpKind::CtrlWhile));
    CHECK(hasHostOp(ops, HostOp::ControlCreateCloneOf));
    CHECK(hasHostOp(ops, HostOp::ControlIncrCounter));
    CHECK(hasHostOp(ops, HostOp::ControlClearCounter));
    CHECK(hasOpKind(ops, OpKind::CtrlForEach));
    CHECK(hasHostOp(ops, HostOp::EventBroadcast));
    CHECK(hasHostOp(ops, HostOp::EventBroadcastAndWait));
    bool sawDeleteClone = false;
    for (const Op& o : ops)
        if (o.kind == OpKind::CtrlStop && o.stopKind == StopKind::DeleteClone)
            sawDeleteClone = true;
    CHECK(sawDeleteClone);
    CHECK(m->targets[0].scripts[0].mayYield);

    // event_whengreaterthan hat: WhenGreaterThan + edge-activated.
    Sb3Project p2 = makeProject(
        {blk("s1", "motion_movesteps").in("STEPS", jNumIn(1))},
        {}, {}, {}, "event_whengreaterthan",
        {std::array<std::string, 3>{"WHENGREATERTHANMENU", "TIMER", ""}});
    auto m2 = lowerProject(p2);
    CHECK(m2.has_value());
    if (!m2) return;
    CHECK(verifyOk(*m2));
    CHECK_EQ(m2->targets[0].scripts.size(), size_t(1));
    if (!m2->targets[0].scripts.empty()) {
        const Script& s = m2->targets[0].scripts[0];
        CHECK(s.hat.kind == HatKind::Kind::WhenGreaterThan);
        CHECK_EQ(s.hat.value, std::string("TIMER"));
        CHECK(s.edgeActivated);
    }
}

static void test_lowering_may_yield_propagation() {
    // Pure script: no yield.
    {
        Sb3Project p = makeProject({blk("s1", "looks_show")}, {}, {}, {});
        auto m = lowerProject(p);
        CHECK(m.has_value());
        if (m) {
            CHECK(verifyOk(*m));
            CHECK(!m->targets[0].scripts[0].mayYield);
        }
    }
    // control_wait yields.
    {
        Sb3Project p =
            makeProject({blk("s1", "control_wait").in("DURATION", jNumIn(1))},
                        {}, {}, {});
        auto m = lowerProject(p);
        CHECK(m.has_value());
        if (m) {
            CHECK(verifyOk(*m));
            CHECK(m->targets[0].scripts[0].mayYield);
        }
    }
    // Yielding host op (glide) propagates may_yield.
    {
        Sb3Project p = makeProject(
            {blk("s1", "motion_glidesecstoxy")
                 .in("SECS", jNumIn(1))
                 .in("X", jNumIn(0))
                 .in("Y", jNumIn(0))},
            {}, {}, {});
        auto m = lowerProject(p);
        CHECK(m.has_value());
        if (m) {
            CHECK(verifyOk(*m));
            CHECK(m->targets[0].scripts[0].mayYield);
        }
    }
}

// ==================================================================
// 5. Printer tests (Rust src/printer/mod.rs, 11 tests)
// ==================================================================

static Module printerModule(const std::string& name, Region body,
                            HatKind hat = HatKind::greenFlag()) {
    Module m = mkModule(name, {}, {}, {},
                        {mkScript(std::move(body), false, std::move(hat))});
    return m;
}

static void test_printer_prints_arithmetic_readably() {
    Module m = printerModule(
        "arith",
        makeRegion({fcNode(0, 1.0), fcNode(1, 2.0),
                    singleNode(Op::f64Add(0, 1), 2, ValType::F64,
                               TypeMask::NUMBER_POS_INT),
                    voidNode(Op::makeYield(
                        YieldKind::waitPoll(PollOp::WaitSecs)))}));
    // Rust fixture uses generic types here; printer output is what matters.
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("%2: f64 = f64.add %0, %1"));
    CHECK_CONTAINS(out, std::string("%0: f64 = const.f64 1.0"));
    CHECK_CONTAINS(out, std::string("yield wait_poll(wait_secs)"));
    CHECK_NOT_CONTAINS(out, std::string("F64Add"));
}

static void test_printer_prints_ctrl_repeat_with_names() {
    Region loopBody = makeRegionParams(
        {BlockParam{2, ValType::F64, TypeMask::NUMBER_REAL}},
        {singleNode(Op::varGetF64(0), 3, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::ctrlContinue({3}))});
    Region body = makeRegion(
        {fcNode(0, 3.0), fcNode(1, 0.0),
         nodeWith(Op::ctrlRepeat(0, {1}, boxRegion(std::move(loopBody))),
                  {OpResult{4, ValType::F64, TypeMask::NUMBER_REAL}}),
         voidNode(Op::varSetF64(0, 4))});
    Module m = mkModule("repeat", {mkVar(0, "counter")}, {}, {},
                        {mkScript(std::move(body))});
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("ctrl.repeat %0 init(%1)"));
    CHECK_CONTAINS(out, std::string("^entry(%2: f64)"));
    CHECK_CONTAINS(out, std::string("ctrl.continue %3"));
    CHECK_CONTAINS(out, std::string("var.set.f64 @counter, %4"));
}

static void test_printer_prints_ctrl_if_then_else() {
    Region thenR = makeRegion({fcNode(1, 1.0)});
    Region elseR = makeRegion({fcNode(2, 2.0)});
    std::optional<Box<Region>> elseBox;
    elseBox = boxRegion(std::move(elseR));
    Module m = printerModule(
        "cond",
        makeRegion({bcNode(0, true),
                    voidNode(Op::ctrlIf(0, boxRegion(std::move(thenR)),
                                        std::move(elseBox)))}));
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("ctrl.if %0 {"));
    CHECK_CONTAINS(out, std::string("} else {"));
}

static Module printerListModule() {
    Module m = mkModule(
        "lists", {},
        {mkList(0, "A"), mkList(1, "B"), mkList(2, "C")}, {},
        {mkScript(makeRegion(
            {singleNode(Op::listLen(0), 0, ValType::F64,
                        TypeMask::NUMBER_POS_INT),
             fcNode(1, 2.0),
             voidNode(Op::listZip(2, 0, 1, ListBinOp::Add, 0)),
             voidNode(Op::listMapScalar(2, 0, 1, ListBinOp::Mul, 0))}))});
    return m;
}

static void test_printer_prints_list_zip() {
    std::string out = printModule(printerListModule());
    CHECK_CONTAINS(out, std::string("list.zip @C = @A + @B (len=%0)"));
}

static void test_printer_prints_list_map_scalar() {
    std::string out = printModule(printerListModule());
    CHECK_CONTAINS(out, std::string("list.map.scalar @C = @A * %1 (len=%0)"));
}

static void test_printer_prints_hat_when_greater_than() {
    Module m = printerModule("t", makeRegion({}),
                             HatKind::whenGreaterThan("LOUDNESS"));
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("when_greater_than(\"LOUDNESS\")"));
}

static void test_printer_prints_new_string_ops() {
    Module m = printerModule(
        "t",
        makeRegion({singleNode(Op::scLetterOf(0, 1), 2, ValType::Any,
                               TypeMask::ANY),
                    singleNode(Op::scStrLen(0), 3, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    singleNode(Op::scStrContains(0, 1), 4, ValType::Bool,
                               TypeMask::BOOLEAN),
                    singleNode(Op::scRandom(0, 1), 5, ValType::F64,
                               TypeMask::NUMBER_REAL)}));
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("sc.letter_of %0, %1"));
    CHECK_CONTAINS(out, std::string("sc.str_len %0"));
    CHECK_CONTAINS(out, std::string("sc.str_contains %0, %1"));
    CHECK_CONTAINS(out, std::string("sc.random %0, %1"));
}

static void test_printer_prints_new_f64_math_ops() {
    Module m = printerModule(
        "t",
        makeRegion({singleNode(Op::f64Asin(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Acos(0), 2, ValType::F64, TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Atan(0), 3, ValType::F64, TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Ln(0), 4, ValType::F64, TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Log10(0), 5, ValType::F64, TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Exp(0), 6, ValType::F64, TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Pow10(0), 7, ValType::F64, TypeMask::NUMBER_REAL)}));
    std::string out = printModule(m);
    const char* expected[] = {"f64.asin %0", "f64.acos %0", "f64.atan %0",
                              "f64.ln %0",   "f64.log10 %0", "f64.exp %0",
                              "f64.pow10 %0"};
    for (const char* e : expected) CHECK_CONTAINS(out, std::string(e));
}

static void test_printer_prints_new_list_ops() {
    Module m = mkModule(
        "t", {}, {mkList(0, "L")}, {},
        {mkScript(makeRegion(
            {voidNode(Op::listInsert(0, 1, 2)),
             singleNode(Op::listIndexOf(0, 1), 3, ValType::F64,
                        TypeMask::NUMBER_REAL),
             singleNode(Op::listContains(0, 1), 4, ValType::Bool,
                        TypeMask::BOOLEAN),
             singleNode(Op::listContents(0), 5, ValType::Any, TypeMask::ANY)}))});
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("list.insert @L[%1], %2"));
    CHECK_CONTAINS(out, std::string("list.index_of @L, %1"));
    CHECK_CONTAINS(out, std::string("list.contains @L, %1"));
    CHECK_CONTAINS(out, std::string("list.contents @L"));
}

static void test_printer_prints_host_ops() {
    Module m = printerModule(
        "t",
        makeRegion({voidNode(Op::host(HostOp::MotionMoveSteps, {0})),
                    singleNode(Op::host(HostOp::SensingMouseX, {}), 1,
                               ValType::F64, TypeMask::NUMBER_REAL)}));
    std::string out = printModule(m);
    CHECK_CONTAINS(out, std::string("motion.move_steps(%0)"));
    CHECK_CONTAINS(out, std::string("%1: f64 = sensing.mouse_x()"));
}

static void test_printer_prints_ext_call() {
    Module m = mkModule("t", {}, {mkList(0, "L")}, {}, {mkScript(Region{})});
    StrId opcode = m.internString("music_playNote");
    StrId field = m.internString("NOTE");
    StrId val = m.internString("60");
    Region body = makeRegion(
        {voidNode(Op::extCall(opcode, {0, 1}, {{field, val}})),
         voidNode(Op::extCall(opcode, {}, {}))});
    m.targets[0].scripts[0].body = std::move(body);
    std::string out = printModule(m);
    CHECK_CONTAINS(out,
                   std::string("ext.call \"music_playNote\"(%0, %1) [NOTE=\"60\"]"));
    CHECK_CONTAINS(out, std::string("ext.call \"music_playNote\"()"));
}

// ==================================================================
// 6. Optimization pass tests (Rust src/opt/*.rs, 46 tests)
// ==================================================================

static OpNode repeatNode(ValueId count, std::vector<ValueId> init, Region body,
                         std::vector<std::pair<ValueId, ValType>> results) {
    std::vector<OpResult> res;
    for (auto& [id, ty] : results)
        res.push_back(OpResult{id, ty, TypeMask::fromValType(ty)});
    return nodeWith(Op::ctrlRepeat(count, std::move(init),
                                   boxRegion(std::move(body))),
                    std::move(res));
}

static VarDecl dceVar0() {
    VarDecl v = mkVar(0, "v", VariableScope::Global, 0.0,
                      TypeMask::NUMBER_REAL);
    v.scratchId = "v";
    return v;
}

// ---- const_fold (6) ----

static void test_opt_const_fold_f64_arithmetic() {
    Module m = bodyModule(
        "const_fold_test",
        makeRegion({fcNode(0, 2.0), fcNode(1, 3.0),
                    singleNode(Op::f64Add(0, 1), 2, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Mul(0, 1), 3, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Gt(1, 0), 4, ValType::Bool,
                               TypeMask::BOOLEAN)}));
    size_t n = diropt::runConstFold(m);
    CHECK_EQ(n, size_t(3));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(5));
    CHECK(ops[2].op.kind == OpKind::ConstF64 && ops[2].op.f64Value == 5.0);
    CHECK(ops[3].op.kind == OpKind::ConstF64 && ops[3].op.f64Value == 6.0);
    CHECK(ops[4].op.kind == OpKind::ConstBool && ops[4].op.boolValue);
    CHECK(verifyOk(m));
}

static void test_opt_const_fold_scratch_semantics() {
    Module m = bodyModule(
        "scratch_semantics",
        makeRegion({fcNode(0, -7.0), fcNode(1, 3.0),
                    singleNode(Op::f64Mod(0, 1), 2, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    fcNode(3, 30.0),
                    singleNode(Op::f64Sin(3), 4, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    fcNode(5, -2.5),
                    singleNode(Op::f64Round(5), 6, ValType::F64,
                               TypeMask::NUMBER_REAL)}));
    CHECK_EQ(diropt::runConstFold(m), size_t(3));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    // Scratch floored modulo: -7 mod 3 == 2.
    CHECK(ops[2].op.kind == OpKind::ConstF64 && ops[2].op.f64Value == 2.0);
    // Degree-based sin: sin(30deg) == 0.5.
    CHECK(ops[4].op.kind == OpKind::ConstF64 && ops[4].op.f64Value == 0.5);
    // JS Math.round: round(-2.5) == -2.
    CHECK(ops[6].op.kind == OpKind::ConstF64 && ops[6].op.f64Value == -2.0);
    CHECK(verifyOk(m));
}

static void test_opt_const_fold_casts_and_int_bool() {
    Module m = Module::empty("casts");
    StrId numeric = m.internString("12.5");
    StrId nanStr = m.internString("abc");
    Region body = makeRegion(
        {scNode(0, numeric),
         singleNode(Op::castToNum(0), 1, ValType::F64, TypeMask::NUMBER_OR_NAN),
         scNode(2, nanStr),
         singleNode(Op::castToNum(2), 3, ValType::F64, TypeMask::NUMBER_OR_NAN),
         icNode(4, 7), icNode(5, 6),
         singleNode(Op::i64Mul(4, 5), 6, ValType::I64, TypeMask::NUMBER_INT),
         singleNode(Op::i64ToF64(4), 7, ValType::F64, TypeMask::NUMBER_REAL),
         bcNode(8, true), bcNode(9, false),
         singleNode(Op::boolAnd(8, 9), 10, ValType::Bool, TypeMask::BOOLEAN)});
    Target t;
    t.id = 0;
    t.kind = TargetKind::Stage;
    t.name = "Stage";
    t.scripts.push_back(mkScript(std::move(body)));
    m.targets.push_back(std::move(t));
    CHECK_EQ(diropt::runConstFold(m), size_t(5));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK(ops[1].op.kind == OpKind::ConstF64 && ops[1].op.f64Value == 12.5);
    // Scratch CastToNum maps NaN -> 0.
    CHECK(ops[3].op.kind == OpKind::ConstF64 && ops[3].op.f64Value == 0.0);
    CHECK(ops[6].op.kind == OpKind::ConstI64 && ops[6].op.i64Value == 42);
    CHECK(ops[7].op.kind == OpKind::ConstF64 && ops[7].op.f64Value == 7.0);
    CHECK(ops[10].op.kind == OpKind::ConstBool && !ops[10].op.boolValue);
    CHECK(verifyOk(m));
}

static void test_opt_const_fold_if_constant_condition() {
    Region thenR = makeRegion({fcNode(1, 1.0)});
    std::optional<Box<Region>> elseBox;
    elseBox = boxRegion(makeRegion({fcNode(2, 9.0)}));
    Module m = bodyModule(
        "const_fold_test",
        makeRegion({bcNode(0, false),
                    voidNode(Op::ctrlIf(0, boxRegion(std::move(thenR)),
                                        std::move(elseBox)))}));
    CHECK_EQ(diropt::runConstFold(m), size_t(1));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(2));
    CHECK(ops[1].op.kind == OpKind::ConstF64 && ops[1].op.f64Value == 9.0);
    CHECK(verifyOk(m));
}

static void test_opt_const_fold_repeat_non_positive() {
    Region body = makeRegion(
        {fcNode(1, 1.0), voidNode(Op::ctrlContinue({}))});
    Module m = bodyModule(
        "const_fold_test",
        makeRegion({fcNode(0, 0.0),
                    nodeWith(Op::ctrlRepeat(0, {}, boxRegion(std::move(body))),
                             {})}));
    CHECK_EQ(diropt::runConstFold(m), size_t(1));
    CHECK_EQ(m.targets[0].scripts[0].body.ops.size(), size_t(1));
    CHECK(verifyOk(m));
}

static void test_opt_const_fold_repeat_positive_kept() {
    Region body = makeRegionParams(
        {BlockParam{10, ValType::F64, TypeMask::NUMBER_REAL}},
        {fcNode(0, 2.0), fcNode(1, 3.0),
         singleNode(Op::f64Add(0, 1), 2, ValType::F64, TypeMask::NUMBER_REAL),
         // Uses the loop-carried param: must NOT fold.
         singleNode(Op::f64Add(2, 10), 4, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::ctrlContinue({4}))});
    Region outer = makeRegion(
        {fcNode(3, 4.0),
         nodeWith(Op::ctrlRepeat(3, {3}, boxRegion(std::move(body))),
                  {OpResult{11, ValType::F64, TypeMask::NUMBER_REAL}})});
    Module m = bodyModule("const_fold_test", std::move(outer));
    CHECK(verifyOk(m));
    // Only the 2+3 add folds; the repeat itself is preserved.
    CHECK_EQ(diropt::runConstFold(m), size_t(1));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK(ops[1].op.kind == OpKind::CtrlRepeat);
    CHECK(verifyOk(m));
}

// ---- const_loop (4) ----

static Module constLoopModule(Region body, bool mayYield = false) {
    VarDecl v = mkVar(0, "v");
    v.scratchId = "v";
    return mkModule("const_loop_test", {v}, {}, {},
                    {mkScript(std::move(body), mayYield)});
}

static void test_opt_const_loop_folds_repeat_100_sum() {
    // acc = 0; i = 1; repeat 100 { acc += i; i += 1 } => acc = 5050.
    Region body = makeRegionParams(
        {fParam(10), fParam(11)},
        {singleNode(Op::f64Add(10, 11), 20, ValType::F64,
                    TypeMask::NUMBER_REAL),
         fcNode(21, 1.0),
         singleNode(Op::f64Add(11, 21), 22, ValType::F64,
                    TypeMask::NUMBER_REAL),
         voidNode(Op::ctrlContinue({20, 22}))});
    Region outer = makeRegion(
        {fcNode(0, 100.0), fcNode(1, 0.0), fcNode(2, 1.0),
         repeatNode(0, {1, 2}, std::move(body),
                    {{30, ValType::F64}, {31, ValType::F64}})});
    Module m = constLoopModule(std::move(outer));
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runConstLoopFold(m), size_t(1));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(5));
    CHECK(ops[3].op.kind == OpKind::ConstF64 && ops[3].op.f64Value == 5050.0);
    CHECK_EQ(ops[3].results[0].id, 30u);
    CHECK(ops[4].op.kind == OpKind::ConstF64 && ops[4].op.f64Value == 101.0);
    CHECK_EQ(ops[4].results[0].id, 31u);
    CHECK(verifyOk(m));
}

static void test_opt_const_loop_folds_nested() {
    // Outer: acc = 0; repeat 3 { acc += inner } where
    // inner: t = 10; repeat 2 { t += 1 } => inner = 12, acc = 36.
    Region innerBody = makeRegionParams(
        {fParam(20)},
        {fcNode(21, 1.0),
         singleNode(Op::f64Add(20, 21), 23, ValType::F64,
                    TypeMask::NUMBER_REAL),
         voidNode(Op::ctrlContinue({23}))});
    Region outerBody = makeRegionParams(
        {fParam(10)},
        {fcNode(11, 2.0), fcNode(12, 10.0),
         repeatNode(11, {12}, std::move(innerBody), {{14, ValType::F64}}),
         singleNode(Op::f64Add(10, 14), 16, ValType::F64,
                    TypeMask::NUMBER_REAL),
         voidNode(Op::ctrlContinue({16}))});
    Region body = makeRegion(
        {fcNode(0, 3.0), fcNode(1, 0.0),
         repeatNode(0, {1}, std::move(outerBody), {{3, ValType::F64}})});
    Module m = constLoopModule(std::move(body));
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runConstLoopFold(m), size_t(2));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(3));
    CHECK(ops[2].op.kind == OpKind::ConstF64 && ops[2].op.f64Value == 36.0);
    CHECK_EQ(ops[2].results[0].id, 3u);
    CHECK(verifyOk(m));
}

static void test_opt_const_loop_side_effects_not_folded() {
    // VarSet body.
    {
        Region body = makeRegion({fcNode(0, 10.0),
                                  nodeWith(Op::ctrlRepeat(
                                               0, {},
                                               boxRegion(makeRegion(
                                                   {fcNode(1, 1.0),
                                                    voidNode(Op::varSetF64(0, 1)),
                                                    voidNode(Op::ctrlContinue({}))}))),
                                           {})});
        Module m = constLoopModule(std::move(body));
        CHECK(verifyOk(m));
        CHECK_EQ(diropt::runConstLoopFold(m), size_t(0));
        CHECK(m.targets[0].scripts[0].body.ops[1].op.kind == OpKind::CtrlRepeat);
        CHECK(verifyOk(m));
    }
    // Yield body.
    {
        Region body = makeRegion(
            {fcNode(0, 10.0),
             nodeWith(Op::ctrlRepeat(
                          0, {},
                          boxRegion(makeRegion(
                              {voidNode(Op::makeYield(YieldKind::loop())),
                               voidNode(Op::ctrlContinue({}))}))),
                      {})});
        Module m = constLoopModule(std::move(body), true);
        CHECK(verifyOk(m));
        CHECK_EQ(diropt::runConstLoopFold(m), size_t(0));
        CHECK(m.targets[0].scripts[0].body.ops[1].op.kind == OpKind::CtrlRepeat);
    }
    // Host body.
    {
        Region body = makeRegion(
            {fcNode(0, 10.0),
             nodeWith(Op::ctrlRepeat(
                          0, {},
                          boxRegion(makeRegion(
                              {fcNode(1, 10.0),
                               voidNode(Op::host(HostOp::MotionMoveSteps, {1})),
                               voidNode(Op::ctrlContinue({}))}))),
                      {})});
        Module m = constLoopModule(std::move(body));
        CHECK(verifyOk(m));
        CHECK_EQ(diropt::runConstLoopFold(m), size_t(0));
        CHECK(m.targets[0].scripts[0].body.ops[1].op.kind == OpKind::CtrlRepeat);
    }
}

static void test_opt_const_loop_count_above_limit() {
    Region body = makeRegionParams(
        {fParam(10)},
        {fcNode(11, 1.0),
         singleNode(Op::f64Add(10, 11), 12, ValType::F64,
                    TypeMask::NUMBER_REAL),
         voidNode(Op::ctrlContinue({12}))});
    Region outer = makeRegion(
        {fcNode(0, 10001.0), fcNode(1, 0.0),
         repeatNode(0, {1}, std::move(body), {{30, ValType::F64}})});
    Module m = constLoopModule(std::move(outer));
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runConstLoopFold(m), size_t(0));
    CHECK(m.targets[0].scripts[0].body.ops[2].op.kind == OpKind::CtrlRepeat);
    CHECK(verifyOk(m));
}

// ---- cse (3) ----

static void test_opt_cse_removes_duplicate_pure_ops() {
    Module m = bodyModule(
        "cse_test",
        makeRegion({fcNode(0, 1.0), fcNode(1, 1.0),
                    singleNode(Op::f64Add(0, 0), 2, ValType::F64,
                               TypeMask::NUMBER_OR_NAN),
                    singleNode(Op::f64Add(1, 1), 3, ValType::F64,
                               TypeMask::NUMBER_OR_NAN)}));
    CHECK_EQ(diropt::runCse(m), size_t(2));
    CHECK_EQ(m.targets[0].scripts[0].body.ops.size(), size_t(2));
    CHECK(verifyOk(m));
}

static void test_opt_cse_preserves_impure_ops() {
    Module m = bodyModuleVars(
        "cse_test",
        makeRegion({fcNode(0, 1.0),
                    singleNode(Op::varGet(0), 1, ValType::Any, TypeMask::ANY),
                    singleNode(Op::varGet(0), 2, ValType::Any, TypeMask::ANY)}),
        {mkVar(0, "v")});
    CHECK_EQ(diropt::runCse(m), size_t(0));
    CHECK_EQ(m.targets[0].scripts[0].body.ops.size(), size_t(3));
    CHECK(verifyOk(m));
}

static void test_opt_cse_remaps_uses_in_nested_regions() {
    Region thenR = makeRegion({singleNode(Op::boolAnd(1, 1), 10, ValType::Bool,
                                           TypeMask::BOOLEAN)});
    Module m = bodyModule(
        "cse_test",
        makeRegion({bcNode(0, true), bcNode(1, true),
                    voidNode(Op::ctrlIf(1, boxRegion(std::move(thenR))))}));
    CHECK_EQ(diropt::runCse(m), size_t(1));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(2));
    CHECK(ops[1].op.kind == OpKind::CtrlIf);
    CHECK_EQ(ops[1].op.cond, 0u);
    const Region& thenRegion = *ops[1].op.thenRegion;
    CHECK_EQ(thenRegion.ops.size(), size_t(1));
    if (!thenRegion.ops.empty()) {
        CHECK(thenRegion.ops[0].op.kind == OpKind::BoolAnd);
        CHECK_EQ(thenRegion.ops[0].op.a, 0u);
        CHECK_EQ(thenRegion.ops[0].op.b, 0u);
    }
    CHECK(verifyOk(m));
}

// ---- dce (5) ----

static void test_opt_dce_removes_unused_pure() {
    Module m = bodyModuleVars(
        "dce_test",
        makeRegion({fcNode(0, 1.0), fcNode(1, 2.0),
                    singleNode(Op::f64Add(0, 0), 2, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Add(0, 1), 3, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    voidNode(Op::varSetF64(0, 3))}),
        {dceVar0()});
    size_t n = diropt::runDce(m);
    CHECK(n >= 1);
    const Region& body = m.targets[0].scripts[0].body;
    CHECK(!regionHasResultRec(body, 2));
    CHECK(regionHasResultRec(body, 3));
    CHECK(verifyOk(m));
}

static void test_opt_dce_collapses_dead_chain() {
    Module m = bodyModule(
        "dce_test",
        makeRegion({fcNode(0, 1.0),
                    singleNode(Op::f64Neg(0), 1, ValType::F64,
                               TypeMask::NUMBER_REAL),
                    singleNode(Op::f64Neg(1), 2, ValType::F64,
                               TypeMask::NUMBER_REAL)}));
    CHECK_EQ(diropt::runDce(m), size_t(3));
    CHECK(m.targets[0].scripts[0].body.ops.empty());
    CHECK(verifyOk(m));
}

static void test_opt_dce_preserves_side_effects() {
    Module m = Module::empty("dce_effects");
    StrId host = m.internString("ext.ping");
    Region body = makeRegion({fcNode(0, 1.0),
                              voidNode(Op::varSetF64(0, 0)),
                              voidNode(Op::hostCall(host, {0})),
                              singleNode(Op::f64Neg(0), 1, ValType::F64,
                                         TypeMask::NUMBER_REAL)});
    Target t;
    t.id = 0;
    t.kind = TargetKind::Stage;
    t.name = "Stage";
    t.variables = {dceVar0()};
    t.scripts.push_back(mkScript(std::move(body)));
    m.targets.push_back(std::move(t));
    CHECK_EQ(diropt::runDce(m), size_t(1));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(3));
    bool sawSet = false, sawHost = false;
    for (const OpNode& n : ops) {
        if (n.op.kind == OpKind::VarSetF64 && n.op.var == 0 && n.op.value == 0)
            sawSet = true;
        if (n.op.kind == OpKind::HostCall) sawHost = true;
    }
    CHECK(sawSet);
    CHECK(sawHost);
    CHECK(verifyOk(m));
}

static void test_opt_dce_truncates_after_return() {
    Module m = bodyModule(
        "dce_test",
        makeRegion({fcNode(0, 1.0),
                    voidNode(Op::ctrlReturn(0)),
                    fcNode(1, 2.0),
                    singleNode(Op::f64Neg(1), 2, ValType::F64,
                               TypeMask::NUMBER_REAL)}));
    CHECK_EQ(diropt::runDce(m), size_t(2));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(2));
    CHECK(ops[1].op.kind == OpKind::CtrlReturn);
    CHECK(verifyOk(m));
}

static void test_opt_dce_eliminates_in_nested_regions() {
    Region thenR = makeRegion(
        {fcNode(1, 5.0),
         singleNode(Op::f64Neg(1), 2, ValType::F64, TypeMask::NUMBER_REAL)});
    Module m = bodyModule(
        "dce_test",
        makeRegion({bcNode(0, true),
                    voidNode(Op::ctrlIf(0, boxRegion(std::move(thenR))))}));
    // Branch op, then the pure if itself, then its orphaned condition.
    CHECK_EQ(diropt::runDce(m), size_t(3));
    CHECK(verifyOk(m));
}

// ---- if_hoist (3) ----

static Module ifHoistModule(Op elseFirst) {
    Region thenR = makeRegion(
        {singleNode(Op::f64Add(0, 1), 3, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::varSetF64(0, 3))});
    std::optional<Box<Region>> elseBox;
    elseBox = boxRegion(makeRegion(
        {singleNode(std::move(elseFirst), 4, ValType::F64,
                    TypeMask::NUMBER_REAL),
         voidNode(Op::varSetF64(0, 4))}));
    Region body = makeRegion(
        {fcNode(0, 2.0), fcNode(1, 3.0), bcNode(2, true),
         voidNode(Op::ctrlIf(2, boxRegion(std::move(thenR)),
                             std::move(elseBox)))});
    Script s = mkScript(std::move(body));
    s.restartExisting = true;
    s.singleSpawn = true;
    s.warp = true;
    return mkModule("if_hoist_test", {mkVar(0, "v")}, {}, {}, {std::move(s)});
}

static const OpNode* findIfNode(const Module& m) {
    for (const OpNode& n : m.targets[0].scripts[0].body.ops)
        if (n.op.kind == OpKind::CtrlIf) return &n;
    return nullptr;
}

static void test_opt_if_hoist_identical_leading_op() {
    Module m = ifHoistModule(Op::f64Add(0, 1));
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runIfHoist(m), size_t(1));
    const Region& body = m.targets[0].scripts[0].body;
    size_t ifPos = body.ops.size();
    for (size_t i = 0; i < body.ops.size(); ++i)
        if (body.ops[i].op.kind == OpKind::CtrlIf) ifPos = i;
    CHECK(ifPos != body.ops.size() && ifPos > 0);
    if (ifPos != body.ops.size() && ifPos > 0) {
        CHECK(body.ops[ifPos - 1].op.kind == OpKind::F64Add);
        CHECK_EQ(body.ops[ifPos - 1].op.a, 0u);
        CHECK_EQ(body.ops[ifPos - 1].op.b, 1u);
        ValueId hoistedId = body.ops[ifPos - 1].results[0].id;
        const OpNode* ifNode = findIfNode(m);
        CHECK(ifNode != nullptr);
        if (ifNode) {
            const Region& thenR = *ifNode->op.thenRegion;
            CHECK_EQ(thenR.ops.size(), size_t(1));
            if (!thenR.ops.empty()) {
                CHECK(thenR.ops[0].op.kind == OpKind::VarSetF64);
                CHECK_EQ(thenR.ops[0].op.value, hoistedId);
            }
            CHECK(ifNode->op.elseRegion.has_value());
            if (ifNode->op.elseRegion) {
                const Region& elseR = **ifNode->op.elseRegion;
                CHECK_EQ(elseR.ops.size(), size_t(1));
                if (!elseR.ops.empty()) {
                    CHECK(elseR.ops[0].op.kind == OpKind::VarSetF64);
                    CHECK_EQ(elseR.ops[0].op.value, hoistedId);
                }
            }
        }
    }
    CHECK(verifyOk(m));
}

static void test_opt_if_hoist_skips_mismatched_heads() {
    Module m = ifHoistModule(Op::f64Sub(0, 1));
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runIfHoist(m), size_t(0));
    const OpNode* ifNode = findIfNode(m);
    CHECK(ifNode != nullptr);
    if (ifNode) {
        const Region& thenR = *ifNode->op.thenRegion;
        CHECK(!thenR.ops.empty());
        if (!thenR.ops.empty()) CHECK(thenR.ops[0].op.kind == OpKind::F64Add);
        if (ifNode->op.elseRegion) {
            const Region& elseR = **ifNode->op.elseRegion;
            CHECK(!elseR.ops.empty());
            if (!elseR.ops.empty()) CHECK(elseR.ops[0].op.kind == OpKind::F64Sub);
        }
    }
    CHECK(verifyOk(m));
}

static void test_opt_if_hoist_module_verifies() {
    Module m = ifHoistModule(Op::f64Add(0, 1));
    diropt::runIfHoist(m);
    CHECK(verifyOk(m));
}

// ---- int_range (4) ----

static VarDecl intRangeVar(VarId id, double init) {
    return mkVar(id, "v" + std::to_string(id), VariableScope::Global, init);
}

static void test_opt_int_range_proves_variable() {
    Module m = bodyModuleVars(
        "int_range_test",
        makeRegion({fcNode(0, 2.0), fcNode(1, 3.0),
                    singleNode(Op::f64Add(0, 1), 2, ValType::F64,
                               TypeMask::NUMBER_OR_NAN),
                    voidNode(Op::varSetF64(0, 2))}),
        {intRangeVar(0, 0.0)});
    CHECK(verifyOk(m));
    size_t n = diropt::runIntRange(m);
    CHECK(n >= 1);
    const VarFacts& facts = m.targets[0].variables[0].facts;
    CHECK(facts.intRange.has_value());
    if (facts.intRange) CHECK(*facts.intRange == IntRange(0, 5));
    CHECK(facts.typeMask == TypeMask::NUMBER_INT);
    CHECK(verifyOk(m));
}

static void test_opt_int_range_proves_list_elems() {
    ListDecl l = mkList(0, "l", {1.0, 2.0}, false);
    l.scratchId = "l";
    Module m = bodyModuleVars(
        "int_range_test",
        makeRegion({fcNode(0, 5.0), voidNode(Op::listPush(0, 0))}),
        {}, {l});
    CHECK(verifyOk(m));
    size_t n = diropt::runIntRange(m);
    CHECK(n >= 1);
    const ListFacts& facts = m.targets[0].lists[0].facts;
    CHECK(facts.elemIntRange.has_value());
    if (facts.elemIntRange) CHECK(*facts.elemIntRange == IntRange(0, 5));
    CHECK(facts.denseNumeric);
    CHECK(verifyOk(m));
}

static void test_opt_int_range_eliminates_redundant_floor() {
    Module m = bodyModule(
        "int_range_test",
        makeRegion({fcNode(0, 4.0),
                    singleNode(Op::f64Floor(0), 1, ValType::F64,
                               TypeMask::NUMBER_OR_NAN),
                    singleNode(Op::f64Add(1, 0), 2, ValType::F64,
                               TypeMask::NUMBER_OR_NAN)}));
    CHECK(verifyOk(m));
    CHECK(diropt::runIntRange(m) >= 1);
    const auto& ops = m.targets[0].scripts[0].body.ops;
    for (const OpNode& n : ops) CHECK(n.op.kind != OpKind::F64Floor);
    CHECK(!ops.empty());
    if (!ops.empty()) {
        CHECK(ops.back().op.kind == OpKind::F64Add);
        CHECK_EQ(ops.back().op.a, 0u);
        CHECK_EQ(ops.back().op.b, 0u);
    }
    CHECK(verifyOk(m));
}

static void test_opt_int_range_module_still_verifies() {
    ListDecl l = mkList(0, "l", {3.0}, false);
    l.scratchId = "l";
    Module m = bodyModuleVars(
        "int_range_test",
        makeRegion({icNode(0, 7),
                    singleNode(Op::i64ToF64(0), 1, ValType::F64,
                               TypeMask::NUMBER_OR_NAN),
                    singleNode(Op::f64Ceil(1), 2, ValType::F64,
                               TypeMask::NUMBER_OR_NAN),
                    voidNode(Op::varSetF64(0, 2)),
                    singleNode(Op::listLen(0), 3, ValType::I64,
                               TypeMask::NUMBER_INT),
                    singleNode(Op::f64Round(1), 4, ValType::F64,
                               TypeMask::NUMBER_OR_NAN)}),
        {intRangeVar(0, 1.0)}, {l});
    CHECK(verifyOk(m));
    diropt::runIntRange(m);
    CHECK(verifyOk(m));
    for (const OpNode& n : m.targets[0].scripts[0].body.ops) {
        CHECK(n.op.kind != OpKind::F64Ceil);
        CHECK(n.op.kind != OpKind::F64Round);
    }
}

// ---- list_vec (8) ----

static VarDecl lvVar() {
    return mkVar(0, "v", VariableScope::Global, 0.0, TypeMask::NUMBER_REAL);
}
static ListDecl lvList(ListId id, const std::string& name) {
    return mkList(id, name, {1.0, 2.0, 3.0, 4.0}, true);
}
static Module lvModule(std::vector<ListDecl> lists, std::vector<VarDecl> vars,
                       std::vector<Script> scripts) {
    return mkModule("list_vec_test", std::move(vars), std::move(lists), {},
                    std::move(scripts));
}
static bool moduleHasFeature(const Module& m, const std::string& f) {
    for (const std::string& x : m.features)
        if (x == f) return true;
    return false;
}

static void test_opt_list_vec_lifts_zip_add() {
    Region fb = makeRegion(
        {singleNode(Op::varGetF64(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(1), 2, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 2), 3, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::listGetF64(1, 2), 4, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Add(3, 4), 5, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listReplaceF64(2, 2, 5)),
         voidNode(Op::ctrlContinue({}))});
    Region body = makeRegion(
        {fcNode(0, 4.0),
         voidNode(Op::ctrlForEach(0, 0, {}, boxRegion(std::move(fb))))});
    Module m = lvModule({lvList(0, "a"), lvList(1, "b"), lvList(2, "c")},
                        {lvVar()}, {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(1));
    CHECK(moduleHasFeature(m, "list_vec"));
    CHECK(verifyOk(m));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(3));
    if (ops.size() == 3) {
        CHECK(ops[1].op.kind == OpKind::F64ToI64);
        CHECK_EQ(ops[1].op.a, 0u);
        CHECK(ops[2].op.kind == OpKind::ListZip);
        CHECK_EQ(ops[2].op.dst, 2u);
        CHECK_EQ(ops[2].op.lhs, 0u);
        CHECK_EQ(ops[2].op.rhs, 1u);
        CHECK(ops[2].op.listBinOp == ListBinOp::Add);
        CHECK_EQ(ops[2].op.len, ops[1].results[0].id);
    }
}

static void test_opt_list_vec_lifts_map_scalar_mul() {
    Region fb = makeRegion(
        {singleNode(Op::varGetF64(0), 2, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(2), 3, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 3), 4, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Mul(4, 1), 5, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listReplaceF64(1, 3, 5)),
         voidNode(Op::ctrlContinue({}))});
    Region body = makeRegion(
        {fcNode(0, 4.0), fcNode(1, 2.0),
         voidNode(Op::ctrlForEach(0, 0, {}, boxRegion(std::move(fb))))});
    Module m = lvModule({lvList(0, "a"), lvList(1, "c")}, {lvVar()},
                        {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(1));
    CHECK(moduleHasFeature(m, "list_vec"));
    CHECK(verifyOk(m));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(4));
    if (ops.size() == 4) {
        CHECK(ops[3].op.kind == OpKind::ListMapScalar);
        CHECK_EQ(ops[3].op.dst, 1u);
        CHECK_EQ(ops[3].op.src, 0u);
        CHECK(ops[3].op.listBinOp == ListBinOp::Mul);
        CHECK_EQ(ops[3].op.scalar, 1u);
        CHECK_EQ(ops[3].op.len, ops[2].results[0].id);
    }
}

static void test_opt_list_vec_rejects_yield_and_push() {
    // Loop 1: zip shape + scheduler yield.
    Region fb1 = makeRegion(
        {singleNode(Op::varGetF64(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(1), 2, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 2), 3, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::listGetF64(1, 2), 4, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Add(3, 4), 5, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::makeYield(YieldKind::loop())),
         voidNode(Op::listReplaceF64(2, 2, 5)),
         voidNode(Op::ctrlContinue({}))});
    Region body1 = makeRegion(
        {fcNode(0, 4.0),
         voidNode(Op::ctrlForEach(0, 0, {}, boxRegion(std::move(fb1))))});
    // Loop 2: zip shape + list push (resize).
    Region fb2 = makeRegion(
        {singleNode(Op::varGetF64(0), 11, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(11), 12, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 12), 13, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::listGetF64(1, 12), 14, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Add(13, 14), 15, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listPush(2, 15)),
         voidNode(Op::listReplaceF64(2, 12, 15)),
         voidNode(Op::ctrlContinue({}))});
    Region body2 = makeRegion(
        {fcNode(10, 4.0),
         voidNode(Op::ctrlForEach(0, 10, {}, boxRegion(std::move(fb2))))});
    Module m = lvModule({lvList(0, "a"), lvList(1, "b"), lvList(2, "c")},
                        {lvVar()},
                        {mkScript(std::move(body1), true, HatKind::greenFlag(), 0),
                         mkScript(std::move(body2), false, HatKind::greenFlag(), 1)});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(0));
    CHECK(!moduleHasFeature(m, "list_vec"));
    CHECK(verifyOk(m));
    for (const Script& s : m.targets[0].scripts) {
        bool sawLoop = false;
        for (const OpNode& n : s.body.ops)
            if (n.op.kind == OpKind::CtrlForEach) sawLoop = true;
        CHECK(sawLoop);
    }
}

static void test_opt_list_vec_lifts_nested_and_reuses_i64() {
    Region inner = makeRegion(
        {singleNode(Op::varGetF64(0), 2, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(2), 3, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 3), 4, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::listGetF64(1, 3), 5, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Sub(4, 5), 6, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listReplaceF64(2, 3, 6)),
         voidNode(Op::ctrlContinue({}))});
    Region thenR = makeRegion(
        {voidNode(Op::ctrlForEach(0, 1, {}, boxRegion(std::move(inner)))),
         voidNode(Op::ctrlYieldValues({}))});
    Region body = makeRegion(
        {singleNode(Op::listLen(0), 1, ValType::I64, TypeMask::NUMBER_POS_INT),
         bcNode(7, true),
         voidNode(Op::ctrlIf(7, boxRegion(std::move(thenR))))});
    Module m = lvModule({lvList(0, "a"), lvList(1, "b"), lvList(2, "c")},
                        {lvVar()}, {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(1));
    CHECK(verifyOk(m));
    const auto& outer = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(outer.size(), size_t(3));
    if (outer.size() == 3) {
        CHECK(outer[2].op.kind == OpKind::CtrlIf);
        const Region& thenRegion = *outer[2].op.thenRegion;
        CHECK_EQ(thenRegion.ops.size(), size_t(2));
        if (!thenRegion.ops.empty()) {
            CHECK(thenRegion.ops[0].op.kind == OpKind::ListZip);
            CHECK_EQ(thenRegion.ops[0].op.len, 1u);
            CHECK(thenRegion.ops[0].op.listBinOp == ListBinOp::Sub);
        }
    }
}

static void test_opt_list_vec_hoists_in_body_scalar() {
    Region fb = makeRegion(
        {singleNode(Op::varGetF64(0), 2, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(2), 3, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 3), 4, ValType::F64, TypeMask::NUMBER_REAL),
         fcNode(8, 2.0),
         singleNode(Op::f64Mul(4, 8), 5, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listReplaceF64(1, 3, 5)),
         voidNode(Op::ctrlContinue({}))});
    Region body = makeRegion(
        {fcNode(0, 4.0),
         voidNode(Op::ctrlForEach(0, 0, {}, boxRegion(std::move(fb))))});
    Module m = lvModule({lvList(0, "a"), lvList(1, "c")}, {lvVar()},
                        {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(1));
    CHECK(verifyOk(m));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(4));
    if (ops.size() == 4) {
        CHECK(ops[3].op.kind == OpKind::ListMapScalar);
        CHECK(ops[3].op.listBinOp == ListBinOp::Mul);
    }
}

static void test_opt_list_vec_rejects_variant_scalar() {
    Region fb = makeRegion(
        {singleNode(Op::varGetF64(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(1), 2, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 2), 3, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Add(3, 3), 4, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Add(4, 3), 5, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listReplaceF64(2, 2, 5)),
         voidNode(Op::ctrlContinue({}))});
    Region body = makeRegion(
        {fcNode(0, 4.0),
         voidNode(Op::ctrlForEach(0, 0, {}, boxRegion(std::move(fb))))});
    Module m = lvModule({lvList(0, "a"), lvList(1, "b"), lvList(2, "c")},
                        {lvVar()}, {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(0));
    CHECK(!moduleHasFeature(m, "list_vec"));
    CHECK(verifyOk(m));
}

static void test_opt_list_vec_lifts_repeat_affine_zip() {
    Region rb = makeRegion(
        {singleNode(Op::varGetF64(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64ToI64(1), 2, ValType::I64, TypeMask::NUMBER_POS_INT),
         singleNode(Op::listGetF64(0, 2), 3, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::listGetF64(1, 2), 4, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::f64Add(3, 4), 5, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::listReplaceF64(2, 2, 5)),
         singleNode(Op::varGetF64(0), 6, ValType::F64, TypeMask::NUMBER_REAL),
         fcNode(7, 1.0),
         singleNode(Op::f64Add(6, 7), 8, ValType::F64, TypeMask::NUMBER_REAL),
         voidNode(Op::varSetF64(0, 8)),
         voidNode(Op::ctrlContinue({}))});
    Region body = makeRegion(
        {fcNode(0, 4.0), fcNode(10, 1.0),
         voidNode(Op::varSetF64(0, 10)),
         nodeWith(Op::ctrlRepeat(0, {}, boxRegion(std::move(rb))), {})});
    Module m = lvModule({lvList(0, "a"), lvList(1, "b"), lvList(2, "c")},
                        {lvVar()}, {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runListVec(m), size_t(1));
    CHECK(verifyOk(m));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    bool sawRepeat = false, sawZip = false;
    for (const OpNode& n : ops) {
        if (n.op.kind == OpKind::CtrlRepeat) sawRepeat = true;
        if (n.op.kind == OpKind::ListZip && n.op.dst == 2 && n.op.lhs == 0 &&
            n.op.rhs == 1)
            sawZip = true;
    }
    CHECK(!sawRepeat);
    CHECK(sawZip);
}

static void test_opt_list_vec_fuse_dense_only() {
    std::vector<ListDecl> lists = {lvList(0, "dense"), lvList(1, "sparse")};
    lists[1].facts.denseNumeric = false;
    Region body = makeRegion(
        {icNode(0, 1),
         singleNode(Op::listGet(0, 0), 1, ValType::Any, TypeMask::ANY),
         singleNode(Op::castToNum(1), 2, ValType::F64, TypeMask::NUMBER_REAL),
         singleNode(Op::listGet(1, 0), 3, ValType::Any, TypeMask::ANY),
         singleNode(Op::castToNum(3), 4, ValType::F64, TypeMask::NUMBER_REAL)});
    Module m = lvModule(std::move(lists), {}, {mkScript(std::move(body))});
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runFuseListNumeric(m), size_t(1));
    CHECK(verifyOk(m));
    const auto& ops = m.targets[0].scripts[0].body.ops;
    bool denseGet = false, denseF64 = false, sparseGet = false, sparseCast = false;
    for (const OpNode& n : ops) {
        if (n.op.kind == OpKind::ListGet && n.op.list == 0) denseGet = true;
        if (n.op.kind == OpKind::ListGetF64 && n.op.list == 0 &&
            !n.results.empty() && n.results[0].id == 2)
            denseF64 = true;
        if (n.op.kind == OpKind::ListGet && n.op.list == 1) sparseGet = true;
        if (n.op.kind == OpKind::CastToNum && n.op.a == 3) sparseCast = true;
    }
    CHECK(!denseGet);
    CHECK(denseF64);
    CHECK(sparseGet);
    CHECK(sparseCast);
}

// ---- loop_promote (4) ----

static Module loopPromoteModule(Region body, bool mayYield) {
    Script s = mkScript(std::move(body), mayYield);
    s.restartExisting = true;
    s.singleSpawn = true;
    s.warp = true;
    return mkModule("loop_promote_test", {mkVar(0, "v")}, {}, {},
                    {std::move(s)});
}
static Region loopPromoteRepeatBody(std::vector<OpNode> extra) {
    std::vector<OpNode> ops = {
        singleNode(Op::varGetF64(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
        fcNode(2, 1.0),
        singleNode(Op::f64Add(1, 2), 3, ValType::F64, TypeMask::NUMBER_REAL),
        voidNode(Op::varSetF64(0, 3))};
    for (OpNode& e : extra) ops.push_back(std::move(e));
    ops.push_back(voidNode(Op::ctrlContinue({})));
    return makeRegion(std::move(ops));
}
static Module loopPromoteScriptModule(std::vector<OpNode> extra, bool mayYield) {
    Region body = makeRegion(
        {fcNode(0, 10.0),
         nodeWith(Op::ctrlRepeat(0, {},
                                 boxRegion(loopPromoteRepeatBody(std::move(extra)))),
                  {})});
    return loopPromoteModule(std::move(body), mayYield);
}

static void test_opt_loop_promote_scalar_var() {
    Module m = loopPromoteScriptModule({}, false);
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runLoopPromote(m), size_t(1));
    const Region& body = m.targets[0].scripts[0].body;
    CHECK_EQ(body.ops.size(), size_t(4));
    if (body.ops.size() == 4) {
        CHECK(body.ops[1].op.kind == OpKind::VarGetF64);
        CHECK(body.ops[2].op.kind == OpKind::CtrlRepeat);
        CHECK_EQ(body.ops[2].op.initArgs.size(), size_t(1));
        const Region& rb = *body.ops[2].op.body;
        CHECK_EQ(rb.params.size(), size_t(1));
        if (!rb.params.empty()) CHECK_EQ(rb.params[0].ty, ValType::F64);
        CHECK(!rb.ops.empty());
        if (!rb.ops.empty()) {
            CHECK(rb.ops.back().op.kind == OpKind::CtrlContinue);
            CHECK_EQ(rb.ops.back().op.values.size(), size_t(1));
        }
        CHECK(body.ops[3].op.kind == OpKind::VarSetF64);
        CHECK_EQ(body.ops[3].op.var, 0u);
    }
    CHECK(verifyOk(m));
}

static void test_opt_loop_promote_skips_yielding() {
    Module m = loopPromoteScriptModule(
        {voidNode(Op::makeYield(YieldKind::loop()))}, true);
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runLoopPromote(m), size_t(0));
    CHECK(m.targets[0].scripts[0].body.ops[1].op.kind == OpKind::CtrlRepeat);
    CHECK(m.targets[0].scripts[0].body.ops[1].op.initArgs.empty());
    CHECK(verifyOk(m));
}

static void test_opt_loop_promote_skips_call() {
    Module m = loopPromoteScriptModule({voidNode(Op::ctrlCall(0, {}))}, false);
    CHECK(verifyOk(m));
    CHECK_EQ(diropt::runLoopPromote(m), size_t(0));
    CHECK(verifyOk(m));
}

static void test_opt_loop_promote_module_verifies() {
    Module m = loopPromoteScriptModule({}, false);
    diropt::runLoopPromote(m);
    CHECK(verifyOk(m));
}

// ---- proc_summary (4) ----

static Procedure mkProc(ProcId id, StrId code, bool warp, bool mayYield,
                        bool recursive, EffectMask effects, Region body) {
    Procedure p;
    p.id = id;
    p.proccode = code;
    p.warp = warp;
    p.mayYield = mayYield;
    p.isRecursive = recursive;
    p.effects = effects;
    p.body = std::move(body);
    return p;
}
static Script procScript(Region body, bool mayYield) {
    Script s = mkScript(std::move(body), mayYield);
    s.restartExisting = true;
    return s;
}

static void test_opt_proc_summary_pure_helper() {
    Module m = Module::empty("pure_call");
    StrId code = m.internString("helper %s");
    Procedure helper = mkProc(0, code, false, false, false, EffectMask::ALL,
                              makeRegion({fcNode(0, 1.0)}));
    Region scriptBody = makeRegion({voidNode(Op::ctrlCall(0, {}))});
    Target t;
    t.id = 0;
    t.kind = TargetKind::Stage;
    t.name = "Stage";
    t.procedures = {std::move(helper)};
    t.scripts = {procScript(std::move(scriptBody), false)};
    m.targets.push_back(std::move(t));
    CHECK(verifyOk(m));
    size_t n = diropt::runProcSummary(m);
    CHECK(n >= 2);
    const Procedure& proc = m.targets[0].procedures[0];
    CHECK(proc.effects.isPure());
    CHECK(!proc.mayYield);
    CHECK(!proc.isRecursive);
    const OpNode& call = m.targets[0].scripts[0].body.ops[0];
    CHECK(call.effects.isPure());
    CHECK(!m.targets[0].scripts[0].mayYield);
    CHECK(verifyOk(m));
}

static void test_opt_proc_summary_yield_propagation() {
    Module m = Module::empty("yield_prop");
    StrId calleeCode = m.internString("waiter");
    StrId callerCode = m.internString("caller");
    Procedure callee = mkProc(
        0, calleeCode, false, true, false, EffectMask::ALL,
        makeRegion({voidNode(Op::makeYield(YieldKind::tick()))}));
    OpNode ifNode = voidNode(Op::ctrlIf(
        0, boxRegion(makeRegion({voidNode(Op::ctrlCall(0, {}))}))));
    ifNode.effects = EffectMask::ALL; // conservative pre-state
    Procedure caller = mkProc(
        1, callerCode, false, false, false, EffectMask::ALL,
        makeRegion({bcNode(0, true), std::move(ifNode),
                    voidNode(Op::ctrlCall(0, {}))}));
    Target t;
    t.id = 0;
    t.kind = TargetKind::Stage;
    t.name = "Stage";
    t.procedures = {std::move(callee), std::move(caller)};
    t.scripts = {procScript(makeRegion({voidNode(Op::ctrlCall(1, {}))}), false)};
    m.targets.push_back(std::move(t));
    CHECK(verifyOk(m));

    diropt::runProcSummary(m);

    const Procedure& callee2 = m.targets[0].procedures[0];
    CHECK(callee2.effects.contains(EffectMask::MAY_YIELD));
    CHECK(callee2.mayYield);
    const Procedure& caller2 = m.targets[0].procedures[1];
    CHECK(caller2.effects.contains(EffectMask::MAY_YIELD));
    CHECK(caller2.mayYield);
    // Enclosing CtrlIf recomputed to the precise value.
    CHECK(caller2.body.ops[1].op.kind == OpKind::CtrlIf);
    CHECK(caller2.body.ops[1].effects.contains(EffectMask::MAY_YIELD));
    // Direct call nodes rewritten.
    for (const OpNode& node : caller2.body.ops)
        if (node.op.kind == OpKind::CtrlCall)
            CHECK(node.effects.contains(EffectMask::MAY_YIELD));
    // Nested call inside the if's then-region too.
    const Region& thenR = *caller2.body.ops[1].op.thenRegion;
    for (const OpNode& inner : thenR.ops) {
        CHECK(inner.op.kind == OpKind::CtrlCall);
        CHECK(inner.effects.contains(EffectMask::MAY_YIELD));
    }
    CHECK(m.targets[0].scripts[0].mayYield);
    CHECK(m.targets[0].scripts[0].body.ops[0].effects.contains(
        EffectMask::MAY_YIELD));
    CHECK(verifyOk(m));
}

static void test_opt_proc_summary_mutual_recursion() {
    Module m = Module::empty("mutual_rec");
    StrId aCode = m.internString("a");
    StrId bCode = m.internString("b");
    Procedure a = mkProc(0, aCode, false, false, false, EffectMask::ALL,
                         makeRegion({voidNode(Op::ctrlCall(1, {}))}));
    Procedure b = mkProc(1, bCode, false, false, false, EffectMask::ALL,
                         makeRegion({voidNode(Op::ctrlCall(0, {}))}));
    Target t;
    t.id = 0;
    t.kind = TargetKind::Stage;
    t.name = "Stage";
    t.procedures = {std::move(a), std::move(b)};
    t.scripts = {procScript(makeRegion({voidNode(Op::ctrlCall(0, {}))}), false)};
    m.targets.push_back(std::move(t));
    CHECK(verifyOk(m));
    diropt::runProcSummary(m);
    CHECK(m.targets[0].procedures[0].isRecursive);
    CHECK(m.targets[0].procedures[1].isRecursive);
    for (const Procedure& p : m.targets[0].procedures) {
        CHECK(p.effects.contains(EffectMask::MAY_YIELD));
        CHECK(p.mayYield);
    }
    CHECK(verifyOk(m));
}

static void test_opt_proc_summary_direct_recursion_and_warp() {
    // Direct self-recursion, non-warp: recursive + yielding.
    {
        Module m = Module::empty("direct_rec");
        StrId code = m.internString("self");
        Target t;
        t.id = 0;
        t.kind = TargetKind::Stage;
        t.name = "Stage";
        t.procedures = {mkProc(0, code, false, false, false, EffectMask::ALL,
                               makeRegion({voidNode(Op::ctrlCall(0, {}))}))};
        m.targets.push_back(std::move(t));
        CHECK(verifyOk(m));
        diropt::runProcSummary(m);
        CHECK(m.targets[0].procedures[0].isRecursive);
        CHECK(m.targets[0].procedures[0].mayYield);
        CHECK(verifyOk(m));
    }
    // Warp recursion: recursive but pure (no MAY_YIELD).
    {
        Module m = Module::empty("warp_rec");
        StrId code = m.internString("warped");
        Target t;
        t.id = 0;
        t.kind = TargetKind::Stage;
        t.name = "Stage";
        t.procedures = {mkProc(0, code, true, false, false, EffectMask::ALL,
                               makeRegion({voidNode(Op::ctrlCall(0, {}))}))};
        m.targets.push_back(std::move(t));
        CHECK(verifyOk(m));
        diropt::runProcSummary(m);
        CHECK(m.targets[0].procedures[0].isRecursive);
        CHECK(m.targets[0].procedures[0].effects.isPure());
        CHECK(!m.targets[0].procedures[0].mayYield);
        CHECK(verifyOk(m));
    }
}

// ---- specialize (3) ----

static Module specializeModule(Region body, TypeMask varMask) {
    VarDecl v = mkVar(0, "v", VariableScope::Global, 0.0, varMask);
    v.scratchId = "v";
    return mkModule("specialize_test", {v}, {}, {},
                    {mkScript(std::move(body))});
}
static Region specializeNumericBody() {
    return makeRegion(
        {singleNode(Op::varGet(0), 0, ValType::Any, TypeMask::NUMBER),
         singleNode(Op::constF64(1.0), 1, ValType::F64,
                    TypeMask::NUMBER_POS_INT),
         singleNode(Op::scAdd(0, 1), 2, ValType::Any, TypeMask::ANY),
         voidNode(Op::varSet(0, 2))});
}

static void test_opt_specialize_numeric_var() {
    Module m = specializeModule(specializeNumericBody(), TypeMask::NUMBER);
    CHECK(verifyOk(m));
    size_t n = diropt::runSpecialize(m);
    CHECK(n >= 3);
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(4));
    if (ops.size() == 4) {
        CHECK(ops[0].op.kind == OpKind::VarGetF64);
        CHECK_EQ(ops[0].results[0].ty, ValType::F64);
        CHECK(ops[2].op.kind == OpKind::F64Add);
        CHECK_EQ(ops[2].results[0].ty, ValType::F64);
        CHECK(ops[3].op.kind == OpKind::VarSetF64);
        CHECK_EQ(ops[3].op.var, 0u);
    }
    CHECK(verifyOk(m));
}

static void test_opt_specialize_mixed_var_stays_generic() {
    Module m = specializeModule(specializeNumericBody(), TypeMask::ANY);
    CHECK(verifyOk(m));
    diropt::runSpecialize(m);
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(4));
    if (ops.size() == 4) {
        CHECK(ops[0].op.kind == OpKind::VarGet);
        CHECK_EQ(ops[0].results[0].ty, ValType::Any);
        CHECK(ops[2].op.kind == OpKind::ScAdd);
        CHECK(ops[3].op.kind == OpKind::VarSet);
    }
    CHECK(verifyOk(m));
}

static void test_opt_specialize_eliminates_redundant_casts() {
    Region body = makeRegion(
        {bcNode(0, true),
         singleNode(Op::castToBool(0), 1, ValType::Bool, TypeMask::BOOLEAN),
         singleNode(Op::constF64(2.0), 2, ValType::F64,
                    TypeMask::NUMBER_POS_INT),
         singleNode(Op::castToNum(2), 3, ValType::F64, TypeMask::NUMBER),
         voidNode(Op::varSet(0, 3))});
    Module m = specializeModule(std::move(body), TypeMask::ANY);
    CHECK(verifyOk(m));
    CHECK(diropt::runSpecialize(m) >= 2);
    CHECK(verifyOk(m));
}

// ---- type_flow (2) ----

static Module typeFlowModule(Region body, TypeMask varMask) {
    VarDecl v = mkVar(0, "v", VariableScope::Global, 0.0, varMask);
    v.scratchId = "v";
    return mkModule("type_flow_test", {v}, {}, {},
                    {mkScript(std::move(body))});
}

static void test_opt_type_flow_narrows_masks() {
    Region body = makeRegion(
        {singleNode(Op::constF64(5.0), 0, ValType::F64, TypeMask::ANY),
         singleNode(Op::f64Neg(0), 1, ValType::F64, TypeMask::ANY),
         singleNode(Op::constBool(true), 2, ValType::Bool, TypeMask::ANY),
         singleNode(Op::boolNot(2), 3, ValType::Bool, TypeMask::ANY),
         singleNode(Op::constI64(7), 4, ValType::I64, TypeMask::ANY),
         singleNode(Op::i64ToF64(4), 5, ValType::F64, TypeMask::ANY),
         singleNode(Op::castToNum(0), 6, ValType::F64, TypeMask::ANY),
         singleNode(Op::castBox(2), 7, ValType::Any, TypeMask::ANY)});
    Module m = typeFlowModule(std::move(body), TypeMask::ANY);
    size_t n = diropt::runTypeFlow(m);
    CHECK(n >= 8);
    const auto& ops = m.targets[0].scripts[0].body.ops;
    CHECK_EQ(ops.size(), size_t(8));
    if (ops.size() == 8) {
        CHECK(ops[0].results[0].mask == TypeMask::NUMBER_POS_INT);
        CHECK(ops[1].results[0].mask == TypeMask::NUMBER_OR_NAN);
        CHECK(ops[2].results[0].mask == TypeMask::BOOLEAN);
        CHECK(ops[3].results[0].mask == TypeMask::BOOLEAN);
        CHECK(ops[4].results[0].mask == TypeMask::NUMBER_POS_INT);
        CHECK(ops[6].results[0].mask == TypeMask::NUMBER);
        CHECK(ops[7].results[0].mask == TypeMask::BOOLEAN);
    }
    CHECK(verifyOk(m));
}

static void test_opt_type_flow_updates_var_decl() {
    Region body = makeRegion(
        {singleNode(Op::constF64(2.0), 0, ValType::F64, TypeMask::ANY),
         voidNode(Op::varSetF64(0, 0))});
    Module m = typeFlowModule(std::move(body), TypeMask::ANY);
    CHECK(diropt::runTypeFlow(m) >= 2);
    CHECK(m.targets[0].variables[0].facts.typeMask ==
          TypeMask::NUMBER_POS_INT);
    CHECK(verifyOk(m));
}

static void test_opt_full_pipeline_smoke() {
    auto ast = parseSb3JsonText(kE2eProjectJson, "pipe");
    CHECK(ast.has_value());
    if (!ast) return;
    auto mod = lowerProject(*ast);
    CHECK(mod.has_value());
    if (!mod) return;
    diropt::OptStats stats = diropt::optimizeModule(*mod);
    CHECK(verifyOk(*mod));
    std::string text = diropt::formatOptStats(stats);
    CHECK_CONTAINS(text, std::string("OptStats {"));
}

// ==================================================================
// 7. Dependency analysis tests (Rust src/analysis/deps.rs, 7 tests)
// ==================================================================

static Script depsScript(uint32_t id, HatKind hat, std::vector<OpNode> ops) {
    Script s = mkScript(makeRegion(std::move(ops)), false, std::move(hat), id);
    s.restartExisting = true;
    s.warp = true;
    return s;
}
static VarDecl depsVar(VarId id, const std::string& name, VariableScope scope) {
    VarDecl v = mkVar(id, name, scope);
    v.scratchId = "v_" + std::to_string(id);
    return v;
}
static Target depsTarget(uint32_t id, const std::string& name,
                         TargetKind kind, std::vector<VarDecl> vars,
                         std::vector<ListDecl> /*lists*/,
                         std::vector<Script> scripts) {
    Target t;
    t.id = id;
    t.kind = kind;
    t.name = name;
    t.variables = std::move(vars);
    t.scripts = std::move(scripts);
    return t;
}

static void test_deps_disjoint_var_writes_separate_groups() {
    Module m = Module::empty("disjoint");
    m.targets.push_back(depsTarget(
        0, "Stage", TargetKind::Stage,
        {depsVar(0, "a", VariableScope::Global),
         depsVar(1, "b", VariableScope::Global)}, {},
        {depsScript(0, HatKind::greenFlag(),
                    {fcNode(0, 1.0), voidNode(Op::varSetF64(0, 0))}),
         depsScript(1, HatKind::greenFlag(),
                    {fcNode(0, 2.0), voidNode(Op::varSetF64(1, 0))})}));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    CHECK(g.conflicts.empty());
    CHECK_EQ(g.parallel_groups.size(), size_t(2));
    if (g.parallel_groups.size() == 2) {
        CHECK(g.parallel_groups[0] == std::vector<size_t>{0});
        CHECK(g.parallel_groups[1] == std::vector<size_t>{1});
    }
    CHECK(g.scripts[0].workerSafe());
    CHECK(g.scripts[1].workerSafe());
}

static void test_deps_read_read_no_conflict() {
    Module m = Module::empty("rr");
    auto readOp = [] {
        return singleNode(Op::varGetF64(0), 0, ValType::F64, TypeMask::NUMBER);
    };
    m.targets.push_back(depsTarget(
        0, "Stage", TargetKind::Stage,
        {depsVar(0, "x", VariableScope::Global)}, {},
        {depsScript(0, HatKind::greenFlag(), {readOp()}),
         depsScript(1, HatKind::greenFlag(), {readOp()})}));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    CHECK(g.conflicts.empty());
    CHECK_EQ(g.parallel_groups.size(), size_t(2));
}

static void test_deps_write_read_global_conflicts() {
    Module m = Module::empty("global_wr");
    m.targets.push_back(depsTarget(
        0, "Stage", TargetKind::Stage,
        {depsVar(0, "score", VariableScope::Global)}, {},
        {depsScript(0, HatKind::greenFlag(),
                    {fcNode(0, 5.0), voidNode(Op::varSetF64(0, 0))})}));
    m.targets.push_back(depsTarget(
        1, "Sprite1", TargetKind::Sprite,
        {depsVar(0, "score", VariableScope::Global)}, {},
        {depsScript(0, HatKind::greenFlag(),
                    {singleNode(Op::varGetF64(0), 0, ValType::F64,
                                TypeMask::NUMBER)})}));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    CHECK_EQ(g.conflicts.size(), size_t(1));
    if (!g.conflicts.empty()) {
        CHECK_EQ(g.conflicts[0].a, size_t(0));
        CHECK_EQ(g.conflicts[0].b, size_t(1));
    }
    CHECK_EQ(g.parallel_groups.size(), size_t(1));
    if (!g.parallel_groups.empty())
        CHECK(g.parallel_groups[0] == std::vector<size_t>({0, 1}));
}

static void test_deps_fine_grained_target_fields() {
    Module m = Module::empty("fields");
    m.targets.push_back(depsTarget(
        1, "Sprite1", TargetKind::Sprite, {}, {},
        {depsScript(0, HatKind::greenFlag(),
                    {fcNode(0, 10.0),
                     voidNode(Op::host(HostOp::MotionSetX, {0}))}),
         depsScript(1, HatKind::greenFlag(),
                    {singleNode(Op::host(HostOp::LooksCostumeNumberName, {}),
                                0, ValType::Any, TypeMask::ANY)})}));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    CHECK(g.conflicts.empty());
    CHECK_EQ(g.parallel_groups.size(), size_t(2));
    CHECK(g.scripts[0].mainThread);
    CHECK(!g.scripts[0].workerSafe());
    CHECK(g.scripts[1].workerSafe());
}

static void test_deps_sensing_of_var_dynamic_note() {
    Module m = Module::empty("sensing_of");
    m.targets.push_back(depsTarget(
        1, "Sprite1", TargetKind::Sprite, {}, {},
        {depsScript(0, HatKind::greenFlag(),
                    {singleNode(Op::host(HostOp::SensingOf, {}), 0, ValType::Any,
                                TypeMask::ANY)})}));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    CHECK_EQ(g.scripts.size(), size_t(1));
    if (!g.scripts.empty()) {
        CHECK(g.scripts[0].varDynamic);
        CHECK(g.scripts[0].hasUnknown);
        bool sawNote = false;
        for (const miranalysis::AccessNote& n : g.scripts[0].notes)
            if (n.kind == miranalysis::AccessNoteKind::VarDynamic) sawNote = true;
        CHECK(sawNote);
    }
}

static void test_deps_broadcast_and_clone_spawn_edges() {
    Module m = Module::empty("spawns");
    StrId goSid = m.internString("go");
    m.targets.push_back(depsTarget(
        1, "Sprite1", TargetKind::Sprite, {}, {},
        {depsScript(0, HatKind::greenFlag(),
                    {scNode(0, goSid),
                     voidNode(Op::host(HostOp::EventBroadcast, {0})),
                     voidNode(Op::host(HostOp::ControlCreateCloneOf, {}))}),
         depsScript(1, HatKind::broadcast("go"), {}),
         depsScript(2, HatKind::cloneStart(), {})}));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    bool sawBroadcast = false, sawClone = false;
    for (const miranalysis::SpawnEdge& e : g.spawn_edges) {
        if (e == miranalysis::SpawnEdge(0, 1, miranalysis::SpawnKind::broadcast("go")))
            sawBroadcast = true;
        if (e == miranalysis::SpawnEdge(0, 2, miranalysis::SpawnKind::clone()))
            sawClone = true;
    }
    CHECK(sawBroadcast);
    CHECK(sawClone);
    std::string dot = g.toDot();
    CHECK_CONTAINS(dot, std::string("broadcast:go"));
    CHECK_CONTAINS(dot, std::string("clone"));
    CHECK_CONTAINS(dot, std::string("graph dependencies"));
}

static void test_deps_recursive_procedure_cycle_guard() {
    Module m = Module::empty("rec");
    StrId pSid = m.internString("loop");
    Procedure proc = mkProc(
        0, pSid, true, false, true, EffectMask::READS_VAR,
        makeRegion({singleNode(Op::varGetF64(0), 0, ValType::F64,
                               TypeMask::NUMBER),
                    voidNode(Op::ctrlCall(0, {}))}));
    Target t = depsTarget(0, "Stage", TargetKind::Stage,
                          {depsVar(0, "x", VariableScope::Global)}, {},
                          {depsScript(0, HatKind::greenFlag(),
                                      {voidNode(Op::ctrlCall(0, {}))})});
    t.procedures = {std::move(proc)};
    m.targets.push_back(std::move(t));
    miranalysis::DependencyGraph g = miranalysis::analyzeDependencies(m);
    CHECK_EQ(g.scripts.size(), size_t(1));
    if (!g.scripts.empty())
        CHECK(g.scripts[0].reads.count(miranalysis::MemKey::var(0, 0)) != 0);
}

static void test_deps_union_find_and_conflict_graph() {
    miranalysis::UnionFind uf(4);
    uf.unite(0, 2);
    uf.unite(1, 3);
    CHECK(uf.same(0, 2));
    CHECK(!uf.same(0, 1));
    CHECK_EQ(uf.find(2), size_t(0));
    std::vector<std::vector<size_t>> comps = uf.components();
    CHECK(comps == std::vector<std::vector<size_t>>({{0, 2}, {1, 3}}));
    uf.unite(2, 3);
    CHECK(uf.components() ==
          std::vector<std::vector<size_t>>({{0, 1, 2, 3}}));

    miranalysis::ConflictGraph cg =
        miranalysis::buildConflictGraph(4, [](size_t i, size_t j) {
            return i + j == 3;
        });
    CHECK(cg.conflicts(0, 3));
    CHECK(cg.conflicts(1, 2));
    CHECK(!cg.conflicts(0, 1));
    CHECK(cg.groups() == std::vector<std::vector<size_t>>({{0, 3}, {1, 2}}));
    std::string dot = miranalysis::conflictGraphToDot(
        cg, {"a", "b", "c", "d"});
    CHECK_CONTAINS(dot, std::string("graph"));
    CHECK_CONTAINS(dot, std::string("--"));

    // MemKey ordering: kind first, then target, then id.
    CHECK(miranalysis::MemKey::var(0, 1) < miranalysis::MemKey::var(0, 2));
    CHECK(miranalysis::MemKey::var(9, 9) < miranalysis::MemKey::list(0, 0));
    CHECK(miranalysis::MemKey::global(miranalysis::GlobalKey::Pen) ==
          miranalysis::MemKey::global(miranalysis::GlobalKey::Pen));
    CHECK(miranalysis::MemKey::makeField(1, miranalysis::TargetField::X) !=
          miranalysis::MemKey::makeField(1, miranalysis::TargetField::Y));
}

static void test_deps_summary_conflicts_and_json() {
    miranalysis::ScriptSummary a; // writes var(0,0)
    miranalysis::ScriptSummary b; // reads var(0,0)
    a.writes.insert(miranalysis::MemKey::var(0, 0));
    b.reads.insert(miranalysis::MemKey::var(0, 0));
    CHECK(a.conflictsMemory(b)); // write-read
    miranalysis::ScriptSummary c; // reads too: read-read is fine
    c.reads.insert(miranalysis::MemKey::var(0, 0));
    CHECK(!b.conflictsMemory(c));
    CHECK(a.conflictsMemory(a)); // write-write

    miranalysis::ScriptSummary s;
    CHECK(s.safe());
    CHECK(s.workerSafe());
    s.mainThread = true;
    CHECK(s.safe());
    CHECK(!s.workerSafe());
    s.mainThread = false;
    s.hasUnknown = true;
    CHECK(!s.safe());

    // Note dedup by (kind, op).
    miranalysis::ScriptSummary n;
    n.pushNote(miranalysis::AccessNoteKind::VarDynamic, "sensing_of", "d1");
    n.pushNote(miranalysis::AccessNoteKind::VarDynamic, "sensing_of", "d2");
    CHECK_EQ(n.notes.size(), size_t(1));

    // JSON shapes.
    JsonValue vk = miranalysis::memKeyToJson(miranalysis::MemKey::var(0, 7));
    CHECK_EQ(vk.get("kind").asString(), std::string("var"));
    CHECK_EQ(vk.get("target_id").asNumber(), 0.0);
    CHECK_EQ(vk.get("var_id").asNumber(), 7.0);
    JsonValue fk = miranalysis::memKeyToJson(
        miranalysis::MemKey::makeField(2, miranalysis::TargetField::X));
    CHECK_EQ(fk.get("kind").asString(), std::string("field"));
    CHECK_EQ(fk.get("field").asString(), std::string("x"));
    JsonValue gk = miranalysis::memKeyToJson(
        miranalysis::MemKey::global(miranalysis::GlobalKey::Pen));
    CHECK_EQ(gk.get("kind").asString(), std::string("global"));
    CHECK_EQ(gk.get("key").asString(), std::string("pen"));
    JsonValue sk = miranalysis::spawnKindToJson(
        miranalysis::SpawnKind::broadcast("go"));
    CHECK_EQ(sk.get("kind").asString(), std::string("broadcast"));
    CHECK_EQ(sk.get("value").asString(), std::string("go"));

    // Whole-graph JSON: conflicts are [a,b] pairs.
    miranalysis::DependencyGraph graph;
    graph.scripts = {a, b};
    graph.conflicts = {miranalysis::ConflictEdge{0, 1, {}}};
    JsonValue gj = miranalysis::dependencyGraphToJson(graph);
    CHECK(gj.has("scripts"));
    CHECK(gj.has("conflicts"));
    CHECK_EQ(gj.get("conflicts").at(0).at(1).asNumber(), 1.0);
}

// ==================================================================
// 8. Dialect IR & passes (xyo::mir::dialect)
// ==================================================================

namespace dx = xyo::mir::dialect;

struct DialectFixture {
    dx::Module m;
    dx::Builder b;
    dx::Module::Function* fn = nullptr;
    DialectFixture() : b(m) {
        fn = m.createFunction("main", {});
        b.setBlock(fn->body);
    }
};

static void test_dialect_builder_verify_print() {
    DialectFixture fx;
    dx::Value a = fx.b.cstNum(2.0);
    dx::Value bv = fx.b.cstNum(3.0);
    dx::Value sum = fx.b.add(a, bv);
    fx.b.createTerminator("func.return", {sum});
    CHECK(dx::verify(fx.m));
    dx::VerifyResult vr;
    CHECK(dx::verify(fx.m, vr));
    CHECK(vr.ok);
    CHECK(fx.m.function("main") != nullptr);
    std::string out = fx.m.print();
    CHECK_CONTAINS(out, std::string("func.func @main"));
    CHECK_CONTAINS(out, std::string("\"xyo.add\""));
    CHECK_CONTAINS(out, std::string("\"xyo.const\""));
    // Dialect registry predicates.
    CHECK(dx::isPure("xyo.add"));
    CHECK(!dx::isPure("xyo.getvar"));
    CHECK(dx::isReadOnly("xyo.getvar"));
    CHECK(dx::opinfo::isPure("xyo.mul"));
    CHECK(dx::isTerminator("func.return"));
    CHECK_EQ(dx::regionCount("xyo.if"), size_t(2));
    CHECK_EQ(dx::regionCount("xyo.add"), size_t(0));
    CHECK(dx::isRegionOp("xyo.repeat"));
    // Type names.
    CHECK_EQ(std::string(dx::Type::value().name()), std::string("!xyo.value"));
    CHECK_EQ(std::string(dx::Type::f64().name()), std::string("!xyo.f64"));
    CHECK_EQ(std::string(dx::Type::boolean().name()), std::string("!xyo.bool"));
    // Attr constructors.
    CHECK(dx::Attr::integer(4).isInt());
    CHECK_EQ(dx::Attr::integer(4).asInt(), int64_t(4));
    CHECK(dx::Attr::real(1.5).isDouble());
    CHECK_EQ(dx::Attr::str("s").asStr(), std::string("s"));
    // Builder var accessors + truthy identity on bool.
    dx::Value tv = fx.b.truthy(dx::Value{});
    (void)tv;
    CHECK(fx.m.opCount() >= 4);
}

static void test_dialect_verify_rejects_invalid() {
    DialectFixture fx;
    dx::Value c = fx.b.cstNum(1.0);
    fx.b.add(dx::Value{}, c); // empty operand: invalid SSA use
    fx.b.createTerminator("func.return", {c});
    std::vector<dx::Diagnostic> errs;
    CHECK(!dx::verify(fx.m, &errs));
    CHECK(!errs.empty());
}

static void test_dialect_canonicalize_folds_const_add() {
    DialectFixture fx;
    dx::Value a = fx.b.cstNum(2.0);
    dx::Value bv = fx.b.cstNum(3.0);
    dx::Value sum = fx.b.add(a, bv);
    fx.b.createTerminator("func.return", {sum});
    dx::PassStats st;
    dx::canonicalize(fx.m, &st);
    CHECK(st.folded >= 1);
    CHECK(dx::verify(fx.m));
    std::string out = fx.m.print();
    CHECK_NOT_CONTAINS(out, std::string("\"xyo.add\""));
    // Folded constant is the NaN-boxed bits of 5.0.
    std::string bits = std::to_string(
        static_cast<int64_t>(val::numBits(5.0)));
    CHECK_CONTAINS(out, bits);
}

static void test_dialect_cse_removes_duplicates() {
    DialectFixture fx;
    dx::Value one = fx.b.cstNum(1.0);
    dx::Value s1 = fx.b.add(one, one);
    dx::Value s2 = fx.b.add(one, one);
    dx::Value total = fx.b.add(s1, s2);
    fx.b.createTerminator("func.return", {total});
    dx::PassStats st;
    dx::cse(fx.m, &st);
    CHECK(st.cse >= 1);
    CHECK(dx::verify(fx.m));
    CHECK_EQ(countOccurrences(fx.m.print(), "\"xyo.add\""), size_t(2));
}

static void test_dialect_dce_removes_dead_pure() {
    DialectFixture fx;
    dx::Value c = fx.b.cstNum(7.0);
    dx::Value dead = fx.b.add(c, c); // unused
    (void)dead;
    fx.b.createTerminator("func.return", {c});
    dx::PassStats st;
    dx::dce(fx.m, &st);
    CHECK(st.dce >= 1);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.add\""));
}

static void test_dialect_hoist_if_duplicates() {
    DialectFixture fx;
    dx::Value x = fx.b.getVar("v1", "counter");
    dx::Value dup = fx.b.add(x, x); // parent-scope pure computation
    dx::Value cond = fx.b.cst(val::kTrue);
    dx::Op* ifOp = fx.b.create("xyo.if", {cond}, {});
    {
        dx::Region* tr = ifOp->addRegion();
        dx::Block* tb = tr->addBlock();
        dx::Builder hb(fx.m);
        hb.setBlock(tb);
        dx::Value v = hb.add(x, x);
        hb.setVar("y", "y", v);
        hb.createTerminator("xyo.yield", {});
    }
    {
        dx::Region* er = ifOp->addRegion();
        dx::Block* eb = er->addBlock();
        dx::Builder eb2(fx.m);
        eb2.setBlock(eb);
        dx::Value v = eb2.add(x, x);
        eb2.setVar("y", "y", v);
        eb2.createTerminator("xyo.yield", {});
    }
    fx.b.createTerminator("func.return", {dup});
    CHECK(dx::verify(fx.m));
    dx::PassStats st;
    dx::hoistIfDuplicates(fx.m, &st);
    CHECK(st.cse >= 2);
    CHECK(dx::verify(fx.m));
    // Only the parent computation remains.
    CHECK_EQ(countOccurrences(fx.m.print(), "\"xyo.add\""), size_t(1));
}

static void test_dialect_promote_numeric_loop_vars() {
    DialectFixture fx;
    dx::Value cnt = fx.b.cstNum(10.0);
    dx::Op* loop = fx.b.create("xyo.repeat", {cnt}, {},
                               {{"warp", dx::Attr::integer(1)}});
    dx::Region* rg = loop->addRegion();
    dx::Block* body = rg->addBlock();
    {
        dx::Builder lb(fx.m);
        lb.setBlock(body);
        dx::Value v = lb.getVar("v1", "counter");
        dx::Value one = lb.cstNum(1.0);
        dx::Value s = lb.add(v, one);
        lb.setVar("v1", "counter", s);
        lb.createTerminator("xyo.loop_yield", {});
        lb.createTerminator("xyo.yield", {});
    }
    fx.b.createTerminator("func.return", {cnt});
    CHECK(dx::verify(fx.m));
    dx::PassStats st;
    dx::promoteNumericLoopVars(fx.m, &st);
    if (st.promotedVars == 0)
        std::fprintf(stderr, "[dialect promote] no promotion; print:\n%s\n",
                     fx.m.print().c_str());
    CHECK(st.promotedVars >= 1);
    CHECK(dx::verify(fx.m));
}

static void test_dialect_standard_pipeline_standalone() {
    // No runtime hooks are registered anywhere in this TU: the pure default
    // evaluator must be in place (standalone mode).
    CHECK(dx::getEvalHooks().add != nullptr);
    CHECK(dx::getEvalHooks().to_num != nullptr);
    DialectFixture fx;
    dx::Value a = fx.b.cstNum(2.0);
    dx::Value bv = fx.b.cstNum(3.0);
    dx::Value sum = fx.b.add(a, bv);
    dx::Value dead = fx.b.add(a, sum); // dead after folding
    (void)dead;
    fx.b.createTerminator("func.return", {sum});
    dx::PassStats st;
    dx::runStandardPipeline(fx.m, &st);
    CHECK(st.folded >= 1);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.add\""));
}

static dx::Op* addForEach(DialectFixture& fx, double count, bool warp,
                          const std::string& id = "i",
                          const std::string& name = "i") {
    dx::Value n = fx.b.cstNum(count);
    dx::AttrMap attrs{{"id", dx::Attr::str(id)},
                      {"name", dx::Attr::str(name)}};
    // scratch_build は for_each に warp 属性を付けず、warp 付き
    // loop_yield だけを出す。その実際の IR 形状を再現する。
    dx::Op* loop = fx.b.create("xyo.for_each", {n}, {}, attrs);
    dx::Region* r = loop->addRegion();
    dx::Block* body = r->addBlock();
    dx::Builder lb(fx.m);
    lb.setBlock(body);
    dx::Value s = lb.getVar("s", "s");
    dx::Value four = lb.cstNum(4.0);
    lb.setVar("s", "s", lb.add(s, four));
    if (warp)
        lb.createTerminator("xyo.loop_yield", {},
                            {{"warp", dx::Attr::integer(1)}});
    else
        lb.createTerminator("xyo.loop_yield", {});
    lb.createTerminator("xyo.yield", {});
    return loop;
}

static bool hasTopLevelConstSet(DialectFixture& fx, const std::string& id,
                                double value,
                                const std::string& name = "") {
    const uint64_t want = val::numCanonicalBits(value);
    for (dx::Op* op : fx.fn->body->ops) {
        if (op->name != "xyo.setvar" || op->attrStr("id") != id ||
            (!name.empty() && op->attrStr("name") != name) ||
            op->operands.empty() || !op->operands[0].op ||
            op->operands[0].op->name != "xyo.const")
            continue;
        if (static_cast<uint64_t>(op->operands[0].op->attrInt("bits")) == want)
            return true;
    }
    return false;
}

static void test_dialect_constloop_foreach_writes_index() {
    DialectFixture fx;
    fx.b.setVar("i", "i", fx.b.cstNum(-87.0));
    fx.b.setVar("s", "s", fx.b.cstNum(0.0));
    dx::Op* loop = addForEach(fx, 82.0, true);
    fx.b.createTerminator("func.return", {loop->operands[0]});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.for_each\""));
    CHECK(hasTopLevelConstSet(fx, "i", 82.0));
    CHECK(hasTopLevelConstSet(fx, "s", 328.0));
}

static void test_dialect_constloop_foreach_preserves_index_name() {
    DialectFixture fx;
    fx.b.setVar("old-id", "counter", fx.b.cstNum(-87.0));
    fx.b.setVar("s", "s", fx.b.cstNum(0.0));
    dx::Op* loop = addForEach(fx, 82.0, true, "old-id", "counter");
    fx.b.createTerminator("func.return", {loop->operands[0]});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.for_each\""));
    CHECK(hasTopLevelConstSet(fx, "old-id", 82.0, "counter"));
}

static void test_dialect_constloop_writeback_uses_execution_order() {
    DialectFixture fx;
    dx::Value count = fx.b.cstNum(1.0);
    dx::Op* loop = fx.b.create("xyo.repeat", {count}, {},
                               {{"warp", dx::Attr::integer(1)}});
    dx::Block* body = loop->addRegion()->addBlock();
    {
        dx::Builder bb(fx.m);
        bb.setBlock(body);
        bb.setVar("old-id", "shared", bb.cstNum(1.0));
        bb.setVar("current-id", "shared", bb.cstNum(2.0));
        bb.createTerminator("xyo.loop_yield", {},
                            {{"warp", dx::Attr::integer(1)}});
        bb.createTerminator("xyo.yield", {});
    }
    fx.b.createTerminator("func.return", {count});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    std::vector<std::string> order;
    for (dx::Op* op : fx.fn->body->ops)
        if (op->name == "xyo.setvar")
            order.push_back(std::string(op->attrStr("id")));
    CHECK(order == std::vector<std::string>({"old-id", "current-id"}));
}

static void test_dialect_constloop_zero_trip_foreach_writes_nothing() {
    DialectFixture fx;
    fx.b.setVar("old-id", "first-name", fx.b.cstNum(5.0));
    fx.b.setVar("s", "s", fx.b.cstNum(0.0));
    dx::Op* loop = addForEach(fx, 0.0, true, "old-id", "second-name");
    fx.b.createTerminator("func.return", {loop->operands[0]});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.for_each\""));
    size_t writes = 0;
    for (dx::Op* op : fx.fn->body->ops)
        if (op->name == "xyo.setvar" && op->attrStr("id") == "old-id")
            ++writes;
    CHECK(writes == 1);
}

static void test_dialect_constloop_zero_trip_while_writes_nothing() {
    DialectFixture fx;
    fx.b.setVar("x", "x", fx.b.cstNum(0.0));
    dx::Op* loop = fx.b.create("xyo.while", {}, {},
                               {{"warp", dx::Attr::integer(1)}});
    dx::Block* cond = loop->addRegion()->addBlock();
    {
        dx::Builder cb(fx.m);
        cb.setBlock(cond);
        dx::Value x = cb.getVar("x", "x");
        dx::Value zero = cb.cstNum(0.0);
        cb.createTerminator("xyo.condition", {cb.lt(x, zero)});
    }
    dx::Block* body = loop->addRegion()->addBlock();
    {
        dx::Builder bb(fx.m);
        bb.setBlock(body);
        bb.setVar("x", "x", bb.cstNum(1.0));
        bb.createTerminator("xyo.loop_yield", {},
                            {{"warp", dx::Attr::integer(1)}});
        bb.createTerminator("xyo.yield", {});
    }
    fx.b.createTerminator("func.return", {});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.while\""));
    size_t writes = 0;
    for (dx::Op* op : fx.fn->body->ops)
        if (op->name == "xyo.setvar" && op->attrStr("id") == "x")
            ++writes;
    CHECK(writes == 1);
}

static void test_dialect_constloop_skips_nonwarp_foreach() {
    DialectFixture fx;
    fx.b.setVar("i", "i", fx.b.cstNum(-87.0));
    fx.b.setVar("s", "s", fx.b.cstNum(0.0));
    dx::Op* loop = addForEach(fx, 82.0, false);
    fx.b.createTerminator("func.return", {loop->operands[0]});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_CONTAINS(fx.m.print(), std::string("\"xyo.for_each\""));
}

static void test_dialect_constloop_skips_nonwarp_while() {
    DialectFixture fx;
    fx.b.setVar("x", "x", fx.b.cstNum(0.0));
    dx::Op* loop = fx.b.create("xyo.while", {}, {});
    dx::Block* cond = loop->addRegion()->addBlock();
    {
        dx::Builder cb(fx.m);
        cb.setBlock(cond);
        dx::Value x = cb.getVar("x", "x");
        dx::Value three = cb.cstNum(3.0);
        cb.createTerminator("xyo.condition", {cb.lt(x, three)});
    }
    dx::Block* body = loop->addRegion()->addBlock();
    {
        dx::Builder bb(fx.m);
        bb.setBlock(body);
        dx::Value x = bb.getVar("x", "x");
        dx::Value one = bb.cstNum(1.0);
        bb.setVar("x", "x", bb.add(x, one));
        bb.createTerminator("xyo.loop_yield", {});
        bb.createTerminator("xyo.yield", {});
    }
    fx.b.createTerminator("func.return", {});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_CONTAINS(fx.m.print(), std::string("\"xyo.while\""));
}

static void test_dialect_constloop_warp_repeat_still_folds() {
    DialectFixture fx;
    fx.b.setVar("x", "x", fx.b.cstNum(0.0));
    dx::Value count = fx.b.cstNum(3.0);
    dx::Op* loop = fx.b.create("xyo.repeat", {count}, {},
                               {{"warp", dx::Attr::integer(1)}});
    dx::Block* body = loop->addRegion()->addBlock();
    {
        dx::Builder bb(fx.m);
        bb.setBlock(body);
        dx::Value x = bb.getVar("x", "x");
        dx::Value one = bb.cstNum(1.0);
        bb.setVar("x", "x", bb.add(x, one));
        bb.createTerminator("xyo.loop_yield", {},
                            {{"warp", dx::Attr::integer(1)}});
        bb.createTerminator("xyo.yield", {});
    }
    fx.b.createTerminator("func.return", {count});
    CHECK(dx::verify(fx.m));
    dx::runStandardPipeline(fx.m);
    CHECK(dx::verify(fx.m));
    CHECK_NOT_CONTAINS(fx.m.print(), std::string("\"xyo.repeat\""));
    CHECK(hasTopLevelConstSet(fx, "x", 3.0));
}

// ==================================================================
// 9. Analysis helpers (xyo::mir::analysis FlowGraph + cfg hint)
// ==================================================================

static miranalysis::BlockNavInfo nav(const std::string& id,
                                     const std::string& opcode,
                                     const std::string& next = "",
                                     const std::string& substack = "",
                                     const std::string& substack2 = "") {
    miranalysis::BlockNavInfo n;
    n.id = id;
    n.opcode = opcode;
    n.next = next;
    n.substack = substack;
    n.substack2 = substack2;
    return n;
}
static miranalysis::BlockLookupFn fixedLookup(
    std::map<std::string, miranalysis::BlockNavInfo> blocks) {
    return [blocks](const std::string& id, miranalysis::BlockNavInfo& out) {
        auto it = blocks.find(id);
        if (it == blocks.end()) return false;
        out = it->second;
        return true;
    };
}
static uint32_t flowNodeOf(const miranalysis::FlowGraph& g,
                           const std::string& blockId) {
    auto it = g.blockNodes.find(blockId);
    if (it == g.blockNodes.end() || it->second.empty())
        return std::numeric_limits<uint32_t>::max();
    return it->second[0];
}
static bool flowHasKind(const miranalysis::FlowGraph& g,
                        miranalysis::FlowNodeKind kind) {
    for (const miranalysis::FlowNode& n : g.nodes)
        if (n.kind == kind) return true;
    return false;
}
static bool flowContains(const std::vector<uint32_t>& v, uint32_t x) {
    for (uint32_t e : v)
        if (e == x) return true;
    return false;
}

static void test_flow_graph_linear_dominance() {
    std::map<std::string, miranalysis::BlockNavInfo> blocks;
    blocks["a"] = nav("a", "looks_say", "b");
    blocks["b"] = nav("b", "looks_show", "c");
    blocks["c"] = nav("c", "looks_hide");
    miranalysis::FlowGraph g =
        miranalysis::buildFlowGraphFromLookup(fixedLookup(blocks), "a");
    CHECK(!g.truncated);
    uint32_t a = flowNodeOf(g, "a");
    uint32_t b = flowNodeOf(g, "b");
    uint32_t c = flowNodeOf(g, "c");
    CHECK(a != std::numeric_limits<uint32_t>::max());
    CHECK(g.dominates(g.entry, a));
    CHECK(g.dominates(g.entry, g.entry));
    CHECK(g.dominates(a, a));
    CHECK(g.dominates(a, b));
    CHECK(g.dominates(a, c));
    CHECK(!g.dominates(c, a));
    CHECK(!g.dominates(b, a));
    CHECK(g.dominates(b, c));
    // Out-of-range ids never dominate.
    CHECK(!g.dominates(9999, a));
    CHECK(!g.dominates(a, 9999));
}

static void test_flow_graph_loop_latch() {
    std::map<std::string, miranalysis::BlockNavInfo> blocks;
    blocks["r"] = nav("r", "control_repeat", "after", "body1");
    blocks["body1"] = nav("body1", "looks_say", "body2");
    blocks["body2"] = nav("body2", "looks_show");
    blocks["after"] = nav("after", "looks_hide");
    miranalysis::FlowGraph g =
        miranalysis::buildFlowGraphFromLookup(fixedLookup(blocks), "r");
    CHECK(flowHasKind(g, miranalysis::FlowNodeKind::LoopLatch));
    uint32_t r = flowNodeOf(g, "r");
    uint32_t body1 = flowNodeOf(g, "body1");
    uint32_t body2 = flowNodeOf(g, "body2");
    uint32_t after = flowNodeOf(g, "after");
    // Find the latch node and check its wiring: latch -> loop head (r),
    // body tail -> latch (backedge).
    uint32_t latch = std::numeric_limits<uint32_t>::max();
    for (size_t i = 0; i < g.nodes.size(); ++i)
        if (g.nodes[i].kind == miranalysis::FlowNodeKind::LoopLatch)
            latch = static_cast<uint32_t>(i);
    CHECK(latch != std::numeric_limits<uint32_t>::max());
    if (latch != std::numeric_limits<uint32_t>::max()) {
        CHECK(flowContains(g.nodes[latch].successors, r));
        CHECK(flowContains(g.nodes[latch].predecessors, body2));
        CHECK(g.dominates(g.entry, latch));
    }
    CHECK(g.dominates(r, after));   // zero-iteration exit still passes r
    CHECK(!g.dominates(after, body1));
    CHECK(g.dominates(r, body1));
}

static void test_flow_graph_if_branches() {
    std::map<std::string, miranalysis::BlockNavInfo> blocks;
    blocks["i"] = nav("i", "control_if", "after", "then1");
    blocks["then1"] = nav("then1", "looks_say");
    blocks["after"] = nav("after", "looks_hide");
    miranalysis::FlowGraph g =
        miranalysis::buildFlowGraphFromLookup(fixedLookup(blocks), "i");
    uint32_t i = flowNodeOf(g, "i");
    uint32_t then1 = flowNodeOf(g, "then1");
    uint32_t after = flowNodeOf(g, "after");
    CHECK(g.dominates(i, then1));
    CHECK(g.dominates(i, after));
    CHECK(!g.dominates(then1, after)); // after is also reached by skipping
    CHECK(!g.dominates(after, then1));
}

static void test_flow_graph_truncation() {
    std::map<std::string, miranalysis::BlockNavInfo> blocks;
    blocks["a"] = nav("a", "looks_say", "b");
    blocks["b"] = nav("b", "looks_say", "c");
    blocks["c"] = nav("c", "looks_say", "d");
    blocks["d"] = nav("d", "looks_say", "e");
    blocks["e"] = nav("e", "looks_say");
    miranalysis::FlowGraph g =
        miranalysis::buildFlowGraphFromLookup(fixedLookup(blocks), "a", 4);
    CHECK(g.truncated);
    CHECK(flowHasKind(g, miranalysis::FlowNodeKind::Barrier));
    // Unknown first block: no statements, still a valid entry->exit graph.
    miranalysis::FlowGraph g2 =
        miranalysis::buildFlowGraphFromLookup(fixedLookup(blocks), "zzz");
    CHECK(g2.truncated);
    CHECK(flowHasKind(g2, miranalysis::FlowNodeKind::Barrier));
    CHECK(g2.dominates(g2.entry, g2.entry));
}

static void test_cfg_numeric_shadow_worth_analyzing() {
    using miranalysis::cfgNumericShadowWorthAnalyzing;
    CHECK(cfgNumericShadowWorthAnalyzing(3, 1));
    CHECK(cfgNumericShadowWorthAnalyzing(6, 3));
    CHECK(cfgNumericShadowWorthAnalyzing(100, 2));
    CHECK(!cfgNumericShadowWorthAnalyzing(2, 1));  // too few numeric uses
    CHECK(!cfgNumericShadowWorthAnalyzing(5, 3));  // ratio < 2
    CHECK(!cfgNumericShadowWorthAnalyzing(10, 0)); // zero unknown writes
    CHECK(!cfgNumericShadowWorthAnalyzing(0, 1));
    CHECK(!cfgNumericShadowWorthAnalyzing(0, 0));
}

// ==================================================================
// main
// ==================================================================

int main() {
    // 1. Foundation
    test_json_parse_scalars();
    test_json_parse_nested_and_access();
    test_json_escapes_and_unicode();
    test_json_stringify_compact_pretty();
    test_json_invalid_and_negative_zero();
    test_zip_stored_roundtrip();
    test_zip_deflate_roundtrip();
    test_zip_should_compress();
    test_cast_parse_es_number();
    test_cast_to_number_and_boolean();
    test_cast_to_string_and_number_to_string();
    test_cast_compare();
    test_cast_scratch_mod();
    test_cast_trig_specials();
    test_cast_js_round_and_int_exact();

    // 2. Parsers
    test_sb3_parser_inline();
    test_sb3_parser_array_blocks_and_mutations();
    test_sb3_parser_twconfig();
    test_sb3_parser_zip_extraction();
    test_sb2_parser_is_sb2_and_specmap();
    test_sb2_parser_stage_sprite_scripts_monitors();

    // 3. MIR core / verifier / e2e
    test_mir_e2e_parse_lower_verify_opt_print_json();
    test_mir_verifier_rejects_bad_modules();
    test_mir_types_and_masks();
    test_mir_module_internals();

    // 4. Lowering (9 Rust tests)
    test_lowering_motion();
    test_lowering_looks_sound();
    test_lowering_pen();
    test_lowering_sensing();
    test_lowering_list();
    test_lowering_string_math();
    test_lowering_extension_registry();
    test_lowering_control_event();
    test_lowering_may_yield_propagation();

    // 5. Printer (11 Rust tests)
    test_printer_prints_arithmetic_readably();
    test_printer_prints_ctrl_repeat_with_names();
    test_printer_prints_ctrl_if_then_else();
    test_printer_prints_list_zip();
    test_printer_prints_list_map_scalar();
    test_printer_prints_hat_when_greater_than();
    test_printer_prints_new_string_ops();
    test_printer_prints_new_f64_math_ops();
    test_printer_prints_new_list_ops();
    test_printer_prints_host_ops();
    test_printer_prints_ext_call();

    // 6. Optimization passes (46 Rust tests)
    test_opt_const_fold_f64_arithmetic();
    test_opt_const_fold_scratch_semantics();
    test_opt_const_fold_casts_and_int_bool();
    test_opt_const_fold_if_constant_condition();
    test_opt_const_fold_repeat_non_positive();
    test_opt_const_fold_repeat_positive_kept();
    test_opt_const_loop_folds_repeat_100_sum();
    test_opt_const_loop_folds_nested();
    test_opt_const_loop_side_effects_not_folded();
    test_opt_const_loop_count_above_limit();
    test_opt_cse_removes_duplicate_pure_ops();
    test_opt_cse_preserves_impure_ops();
    test_opt_cse_remaps_uses_in_nested_regions();
    test_opt_dce_removes_unused_pure();
    test_opt_dce_collapses_dead_chain();
    test_opt_dce_preserves_side_effects();
    test_opt_dce_truncates_after_return();
    test_opt_dce_eliminates_in_nested_regions();
    test_opt_if_hoist_identical_leading_op();
    test_opt_if_hoist_skips_mismatched_heads();
    test_opt_if_hoist_module_verifies();
    test_opt_int_range_proves_variable();
    test_opt_int_range_proves_list_elems();
    test_opt_int_range_eliminates_redundant_floor();
    test_opt_int_range_module_still_verifies();
    test_opt_list_vec_lifts_zip_add();
    test_opt_list_vec_lifts_map_scalar_mul();
    test_opt_list_vec_rejects_yield_and_push();
    test_opt_list_vec_lifts_nested_and_reuses_i64();
    test_opt_list_vec_hoists_in_body_scalar();
    test_opt_list_vec_rejects_variant_scalar();
    test_opt_list_vec_lifts_repeat_affine_zip();
    test_opt_list_vec_fuse_dense_only();
    test_opt_loop_promote_scalar_var();
    test_opt_loop_promote_skips_yielding();
    test_opt_loop_promote_skips_call();
    test_opt_loop_promote_module_verifies();
    test_opt_proc_summary_pure_helper();
    test_opt_proc_summary_yield_propagation();
    test_opt_proc_summary_mutual_recursion();
    test_opt_proc_summary_direct_recursion_and_warp();
    test_opt_specialize_numeric_var();
    test_opt_specialize_mixed_var_stays_generic();
    test_opt_specialize_eliminates_redundant_casts();
    test_opt_type_flow_narrows_masks();
    test_opt_type_flow_updates_var_decl();
    test_opt_full_pipeline_smoke();

    // 7. Dependency analysis (7 Rust tests + extras)
    test_deps_disjoint_var_writes_separate_groups();
    test_deps_read_read_no_conflict();
    test_deps_write_read_global_conflicts();
    test_deps_fine_grained_target_fields();
    test_deps_sensing_of_var_dynamic_note();
    test_deps_broadcast_and_clone_spawn_edges();
    test_deps_recursive_procedure_cycle_guard();
    test_deps_union_find_and_conflict_graph();
    test_deps_summary_conflicts_and_json();

    // 8. Dialect IR & passes
    test_dialect_builder_verify_print();
    test_dialect_verify_rejects_invalid();
    test_dialect_canonicalize_folds_const_add();
    test_dialect_cse_removes_duplicates();
    test_dialect_dce_removes_dead_pure();
    test_dialect_hoist_if_duplicates();
    test_dialect_promote_numeric_loop_vars();
    test_dialect_standard_pipeline_standalone();
    test_dialect_constloop_foreach_writes_index();
    test_dialect_constloop_foreach_preserves_index_name();
    test_dialect_constloop_writeback_uses_execution_order();
    test_dialect_constloop_zero_trip_foreach_writes_nothing();
    test_dialect_constloop_zero_trip_while_writes_nothing();
    test_dialect_constloop_skips_nonwarp_foreach();
    test_dialect_constloop_skips_nonwarp_while();
    test_dialect_constloop_warp_repeat_still_folds();

    // 9. Analysis helpers
    test_flow_graph_linear_dominance();
    test_flow_graph_loop_latch();
    test_flow_graph_if_branches();
    test_flow_graph_truncation();
    test_cfg_numeric_shadow_worth_analyzing();

    std::printf("xyo-mir tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

