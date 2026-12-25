// xyo-cpp: JIT コンパイル時に使う索引・作業表のテスト。
//   - FlatMap: std::map と同じ内容になるか（衝突・拡張・clear 後の再利用）
//   - Blocks::getProcedureDefinition: 索引が編集に追従し、同名定義は
//     ロード順で最初のものを選ぶか
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>

#include "engine/runtime.hpp"
#include "jit/native/flat_map.hpp"
#include "model/blocks.hpp"

using namespace xyo;

namespace {

int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

struct WeakHash {
    // わざと衝突させ、線形探索と clear の連鎖消去を通す。
    size_t operator()(uint32_t v) const { return v % 7; }
};

void testFlatMap() {
    native::FlatMap<uint32_t, int, WeakHash> flat;
    uint32_t rng = 12345;
    const auto next = [&rng] {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    CHECK(flat.empty() && flat.find(1) == flat.end() && flat.count(1) == 0);
    // 大きい表のあとに小さい表、の順でも前回の残りが見えないこと。
    for (const int inserts : {300, 5, 0, 40, 900, 1}) {
        flat.clear();
        CHECK(flat.empty());
        std::map<uint32_t, int> reference;
        for (int i = 0; i < inserts; ++i) {
            const uint32_t key = next() % 500;
            if (i % 3 == 0) {
                flat.emplace(key, i);
                reference.emplace(key, i);
            } else {
                flat[key] += i;
                reference[key] += i;
            }
        }
        CHECK(flat.size() == reference.size());
        bool same = true;
        for (uint32_t key = 0; key < 500; ++key) {
            const auto want = reference.find(key);
            const auto got = flat.find(key);
            same &= (want == reference.end()) == (got == flat.end());
            if (want != reference.end() && got != flat.end())
                same &= got->second == want->second;
        }
        CHECK(same);
    }
}

void addDefinition(Blocks& blocks, const std::string& id,
                   const std::string& code) {
    Block prototype;
    prototype.id = id + "-proto";
    prototype.opcode = "procedures_prototype";
    prototype.shadow = true;
    prototype.mutation.emplace();
    prototype.mutation->attrs["proccode"] = code;
    blocks.createBlock(std::move(prototype));
    Block definition;
    definition.id = id;
    definition.opcode = "procedures_definition";
    definition.topLevel = true;
    definition.inputs.set("custom_block", BlockInput{id + "-proto", {}});
    blocks.createBlock(std::move(definition));
}

void testProcedureIndex() {
    Runtime rt;
    Blocks blocks(&rt);
    CHECK(blocks.getProcedureDefinition("a").empty());
    addDefinition(blocks, "first", "a");
    addDefinition(blocks, "second", "a");
    addDefinition(blocks, "other", "b %s");
    CHECK(blocks.getProcedureDefinition("a") == "first");
    CHECK(blocks.getProcedureDefinition("b %s") == "other");
    CHECK(blocks.getProcedureDefinition("missing").empty());
    // 「無い」と答えた後に足した定義も見つかること。
    addDefinition(blocks, "late", "missing");
    CHECK(blocks.getProcedureDefinition("missing") == "late");
    blocks.deleteBlock("first");
    CHECK(blocks.getProcedureDefinition("a") == "second");
    blocks.deleteBlock("second");
    CHECK(blocks.getProcedureDefinition("a").empty());
    CHECK(blocks.getProcedureDefinition("b %s") == "other");
}

} // namespace

int test_compile_tables_main() {
    testFlatMap();
    testProcedureIndex();
    std::printf("compile tables: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail;
}
