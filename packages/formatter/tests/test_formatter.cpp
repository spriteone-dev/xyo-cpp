#include "xyo_fmt/sb3_format.hpp"
#include "xyo_mir/json.hpp"
#include "xyo_mir/zip.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int gPass = 0;
int gFail = 0;

void check(bool cond, const char* msg) {
    if (cond) {
        ++gPass;
    } else {
        ++gFail;
        std::fprintf(stderr, "FAIL: %s\n", msg);
    }
}

void testColumnsAndIdempotence() {
    const char* json = R"({
        "targets": [{
            "isStage": false,
            "name": "Sprite1",
            "blocks": {
                "h1": {"opcode": "event_whenflagclicked", "next": "s1", "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 13, "y": 215},
                "s1": {"opcode": "motion_movesteps", "next": null, "parent": "h1", "inputs": {}, "fields": {}, "topLevel": false},
                "h2": {"opcode": "event_whenkeypressed", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 55, "y": 27},
                "h3": {"opcode": "event_whenbroadcastreceived", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 520, "y": 99}
            },
            "comments": {
                "c1": {"blockId": "s1", "x": 200, "y": 250, "width": 200, "height": 100, "minimized": false, "text": "hello"}
            }
        }]
    })";

    xyo::fmt::FormatOptions opts;
    auto res1 = xyo::fmt::formatProjectJson(json, opts);
    check(res1.ok, "columns: formatProjectJson ok");
    check(res1.stats.changed, "columns: changed on first pass");
    check(res1.stats.scriptsTotal == 3, "columns: 3 scripts total");
    check(res1.stats.columnsTotal == 2, "columns: 2 columns detected");
    check(res1.stats.commentsShifted == 1, "columns: attached comment shifted");

    auto parsed = xyo::mir::jsonParse(res1.json);
    const auto& blocks = parsed.get("targets").at(0).get("blocks");
    double h2x = blocks.get("h2").get("x").asNumber();
    double h2y = blocks.get("h2").get("y").asNumber();
    double h1x = blocks.get("h1").get("x").asNumber();
    double h1y = blocks.get("h1").get("y").asNumber();
    double h3x = blocks.get("h3").get("x").asNumber();
    double h3y = blocks.get("h3").get("y").asNumber();

    check(h2x == 40.0 && h2y == 40.0, "columns: h2 placed at top of col 0");
    check(h1x == 40.0 && h1y > h2y, "columns: h1 placed below h2 in col 0");
    check(h3x > h2x && h3y == 40.0, "columns: h3 placed at top of col 1");

    // 紐づけコメント c1 が h1 の移動量 (dx, dy) と一致していること
    const auto& c1 = parsed.get("targets").at(0).get("comments").get("c1");
    double dx = h1x - 13.0;
    double dy = h1y - 215.0;
    check(std::fabs(c1.get("x").asNumber() - std::round(200.0 + dx)) < 1e-6, "columns: comment x shifted by dx");
    check(std::fabs(c1.get("y").asNumber() - std::round(250.0 + dy)) < 1e-6, "columns: comment y shifted by dy");

    // 2 回目は冪等（changed == false）
    auto res2 = xyo::fmt::formatProjectJson(res1.json, opts);
    check(res2.ok, "idempotence: second pass ok");
    check(!res2.stats.changed, "idempotence: second pass has changed == false");
    check(res2.stats.scriptsMoved == 0, "idempotence: 0 scripts moved on second pass");
}

void testOrphansAndUnusedProcs() {
    const char* json = R"({
        "targets": [{
            "isStage": false,
            "name": "Sprite1",
            "blocks": {
                "h1": {"opcode": "event_whenflagclicked", "next": "call1", "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 10, "y": 10},
                "call1": {"opcode": "procedures_call", "next": null, "parent": "h1", "inputs": {}, "fields": {}, "mutation": {"proccode": "used_proc"}, "topLevel": false},
                "def_used": {"opcode": "procedures_definition", "next": null, "parent": null, "inputs": {"custom_block": [1, "proto_used"]}, "fields": {}, "topLevel": true, "x": 300, "y": 10},
                "proto_used": {"opcode": "procedures_prototype", "next": null, "parent": "def_used", "inputs": {}, "fields": {}, "mutation": {"proccode": "used_proc"}, "shadow": true, "topLevel": false},
                "def_unused": {"opcode": "procedures_definition", "next": null, "parent": null, "inputs": {"custom_block": [1, "proto_unused"]}, "fields": {}, "topLevel": true, "x": 600, "y": 10},
                "proto_unused": {"opcode": "procedures_prototype", "next": null, "parent": "def_unused", "inputs": {}, "fields": {}, "mutation": {"proccode": "unused_proc"}, "shadow": true, "topLevel": false},
                "orphan1": {"opcode": "motion_movesteps", "next": "orphan2", "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 900, "y": 10},
                "orphan2": {"opcode": "motion_turnright", "next": null, "parent": "orphan1", "inputs": {}, "fields": {}, "topLevel": false}
            },
            "comments": {
                "c_orphan": {"blockId": "orphan2", "x": 950, "y": 50, "width": 100, "height": 100, "minimized": false, "text": "bye"}
            }
        }]
    })";

    xyo::fmt::FormatOptions opts;
    opts.deleteOrphans = true;
    opts.deleteUnusedProcedures = true;
    auto res = xyo::fmt::formatProjectJson(json, opts);
    check(res.ok, "prune: ok");
    check(res.stats.orphansFound == 1 && res.stats.orphansDeleted == 1, "prune: orphan deleted");
    check(res.stats.unusedProcsFound == 1 && res.stats.unusedProcsDeleted == 1, "prune: unused proc deleted");

    auto parsed = xyo::mir::jsonParse(res.json);
    const auto& blocks = parsed.get("targets").at(0).get("blocks");
    check(blocks.has("h1"), "prune: h1 kept");
    check(blocks.has("def_used") && blocks.has("proto_used"), "prune: used proc kept");
    check(!blocks.has("def_unused") && !blocks.has("proto_unused"), "prune: unused proc removed");
    check(!blocks.has("orphan1") && !blocks.has("orphan2"), "prune: orphan stack removed");
    check(!parsed.get("targets").at(0).get("comments").has("c_orphan"), "prune: orphan comment removed");
}

void testSingleAndCategoryModes() {
    const char* json = R"({
        "targets": [{
            "isStage": false,
            "name": "Sprite1",
            "blocks": {
                "p1": {"opcode": "procedures_definition", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 10, "y": 10},
                "f1": {"opcode": "event_whenflagclicked", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "x": 500, "y": 200}
            },
            "comments": {}
        }]
    })";

    xyo::fmt::FormatOptions singleOpts;
    singleOpts.mode = xyo::fmt::LayoutMode::SingleColumn;
    auto rSingle = xyo::fmt::formatProjectJson(json, singleOpts);
    check(rSingle.ok && rSingle.stats.columnsTotal == 1, "single: 1 column");

    xyo::fmt::FormatOptions catOpts;
    catOpts.mode = xyo::fmt::LayoutMode::ByCategory;
    auto rCat = xyo::fmt::formatProjectJson(json, catOpts);
    check(rCat.ok && rCat.stats.columnsTotal == 2, "category: 2 columns");
    auto parsed = xyo::mir::jsonParse(rCat.json);
    const auto& blocks = parsed.get("targets").at(0).get("blocks");
    check(blocks.get("f1").get("x").asNumber() < blocks.get("p1").get("x").asNumber(),
          "category: green flag placed to the left of procedure definition");
}

void testSb3RoundTripAndPerf() {
    // 1000 スクリプトを含む合成 SB3 を生成してフォーマット速度とアセット保持を検証
    std::string proj = R"({"targets":[{"isStage":true,"name":"Stage","blocks":{)";
    for (int i = 0; i < 1000; ++i) {
        if (i > 0) proj += ",";
        int col = i % 10;
        int row = i / 10;
        proj += "\"b" + std::to_string(i) + "\":{\"opcode\":\"event_whenflagclicked\",\"next\":null,\"parent\":null,\"inputs\":{},\"fields\":{},\"topLevel\":true,\"x\":" +
                std::to_string(col * 300 + 17) + ",\"y\":" + std::to_string(row * 150 + 23) + "}";
    }
    proj += R"(},"comments":{}}]})";

    xyo::mir::ZipWriter zw;
    zw.addFile("project.json", std::vector<uint8_t>(proj.begin(), proj.end()));
    std::vector<uint8_t> dummyAsset = {'P', 'N', 'G', 1, 2, 3, 4};
    zw.addFile("asset123.png", dummyAsset);
    auto sb3Bytes = zw.finish();

    auto t0 = std::chrono::steady_clock::now();
    auto res = xyo::fmt::formatSb3(sb3Bytes.data(), sb3Bytes.size());
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    check(res.ok, "sb3: formatSb3 ok");
    check(res.stats.scriptsTotal == 1000, "sb3: 1000 scripts");
    check(res.stats.columnsTotal == 10, "sb3: 10 columns preserved");

    xyo::mir::ZipReader zr;
    check(xyo::mir::ZipReader::open(res.data.data(), res.data.size(), zr), "sb3: output zip valid");
    const auto* assetEntry = zr.find("asset123.png");
    check(assetEntry != nullptr, "sb3: asset preserved");
    std::vector<uint8_t> extracted;
    check(assetEntry && zr.extract(*assetEntry, extracted) && extracted == dummyAsset,
          "sb3: asset bytes identical");

    std::fprintf(stdout, "[perf] 1000-script SB3 formatted in %.2f ms\n", ms);
}

} // namespace

int main() {
    testColumnsAndIdempotence();
    testOrphansAndUnusedProcs();
    testSingleAndCategoryModes();
    testSb3RoundTripAndPerf();

    std::fprintf(stdout, "xyo-fmt-tests: %d passed, %d failed\n", gPass, gFail);
    return gFail == 0 ? 0 : 1;
}
