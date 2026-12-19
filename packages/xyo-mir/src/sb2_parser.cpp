// xyo-mir: SB2 (Scratch 2.0) project.json → 標準化 Sb3Project。
// 変換規則は packages/xyo-cpp/src/load/sb2.cpp の移植であり、opcode/引数
// の対応は sb2_specmap.hpp のテーブルを正としてそのまま使う。
// xyo-cpp 側はパーサ本体をこちらへ委譲できるよう、
// normalizeSb2OpSpec / parseSb2ProcedureArgMap 等も公開している。
#include "xyo_mir/sb2_parser.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "xyo_mir/cast.hpp"

namespace xyo::mir {

namespace {

// StringUtil.replaceUnsafeChars（sb2.cpp の replaceUnsafe と同一）
std::string replaceUnsafeStr(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '<': out += "lt"; break;
        case '>': out += "gt"; break;
        case '&': out += "amp"; break;
        case '\'': out += "apos"; break;
        case '"': out += "quot"; break;
        default: out += c; break;
        }
    }
    return out;
}

// toU8 相当: 数値は JS 文字列化、真偽値は "true"/"false"、文字列はそのまま。
std::string toDisplayString(const JsonValue& v) {
    if (v.isNumber()) return cast::numberToString(v.asNumber());
    if (v.isBool()) return v.asBool() ? "true" : "false";
    return v.asString();
}

std::string lowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

std::string upperAscii(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    return s;
}

JsonValue fieldArrayOf(const JsonValue& value, const std::string& id) {
    JsonArray a;
    a.push_back(value);
    if (!id.empty()) a.push_back(JsonValue(id));
    return JsonValue(std::move(a));
}

// SB3 inputs 形式: [1, shadow]=同ブロック shadow / [2, block]=shadow 無し /
// [3, block, shadow]=両方。空 block は null。
JsonValue encodeInput(const std::string& blockId, const std::string& shadowId) {
    JsonArray a;
    if (!shadowId.empty()) {
        if (blockId == shadowId) {
            a.push_back(JsonValue(1.0));
            a.push_back(JsonValue(blockId));
        } else {
            a.push_back(JsonValue(3.0));
            a.push_back(JsonValue(blockId));
            a.push_back(JsonValue(shadowId));
        }
    } else {
        a.push_back(JsonValue(2.0));
        a.push_back(blockId.empty() ? JsonValue() : JsonValue(blockId));
    }
    return JsonValue(std::move(a));
}

// 変数型名（xyo-cpp variable.hpp の定数と同一値）。
constexpr const char* kScalarType = "";
constexpr const char* kListType = "list";

struct Sb2Ctx {
    int counter = 0;
    std::string nextUid() { return "sb2-" + std::to_string(++counter); }

    // lowercased broadcast name -> id（全ターゲット共有）
    std::map<std::string, std::string> broadcastMsgMap;
    std::string emptyMsgName;
    // "name-type" -> id（ステージ変数）
    std::unordered_map<std::string, std::string> globalVarIds;
    std::string stageOrigName;
    // project.targets の index -> indexInLibrary（NaN = 未定義）
    std::vector<std::pair<size_t, double>> paneOrder;

    std::string addBroadcastMsg(const std::string& name) {
        std::string key = lowerAscii(name);
        if (key.empty()) key = emptyMsgName;
        std::string id = "broadcastMsgId-" + replaceUnsafeStr(key);
        broadcastMsgMap[key] = id;
        return id;
    }
};

struct VarIdGetter {
    Sb2Ctx& ctx;
    std::string targetId;
    bool topLevel;

    std::string operator()(const std::string& name, const char* type) const {
        std::string key = name + "-" + type;
        if (topLevel) {
            std::string id = targetId + "-" + replaceUnsafeStr(name) + "-" + type;
            ctx.globalVarIds[key] = id;
            return id;
        }
        auto it = ctx.globalVarIds.find(key);
        if (it != ctx.globalVarIds.end()) return it->second;
        return targetId + "-" + replaceUnsafeStr(name) + "-" + type;
    }
};

// JS のパース中ブロック（children は flatten 前）
struct PB {
    Sb3Block block;
    std::vector<PB> children;
};

bool parseBlock(const JsonValue& sb2block, Sb2Ctx& ctx, const VarIdGetter& getVarId,
                const Sb2ArgSpec* parentExpectedArg, PB& out);
std::vector<PB> parseBlockList(const JsonValue& blockList, Sb2Ctx& ctx,
                               const VarIdGetter& getVarId,
                               const Sb2ArgSpec* expectedArg) {
    std::vector<PB> result;
    size_t prev = SIZE_MAX;
    for (const JsonValue& jblock : blockList.asArray()) {
        PB pb;
        if (!parseBlock(jblock, ctx, getVarId, expectedArg, pb)) continue;
        result.push_back(std::move(pb));
        if (prev != SIZE_MAX) {
            result.back().block.parent = result[prev].block.id;
            result[prev].block.next = result.back().block.id;
        }
        prev = result.size() - 1;
    }
    return result;
}

bool parseBlock(const JsonValue& sb2block, Sb2Ctx& ctx, const VarIdGetter& getVarId,
                const Sb2ArgSpec* parentExpectedArg, PB& out) {
    if (!sb2block.isArray() || sb2block.asArray().empty()) return false;
    const JsonArray& arr = sb2block.asArray();
    const std::string oldOpcode = arr[0].asString();

    Sb2BlockSpec spec = normalizeSb2OpSpec(oldOpcode, &sb2block);
    if (!spec.opcode) return false; // 未知 op はスキップ

    out.block.id = ctx.nextUid();
    out.block.opcode = spec.opcode;

    for (size_t i = 0; i < spec.argMap.size(); ++i) {
        const Sb2ArgSpec& expectedArg = spec.argMap[i];
        const JsonValue kNull;
        const JsonValue& provided = i + 1 < arr.size() ? arr[i + 1] : kNull;
        bool shadowObscured = false;

        if (expectedArg.type && std::strcmp(expectedArg.type, "input") == 0) {
            const std::string inputUid = ctx.nextUid();
            const std::string inputName = expectedArg.inputName ? expectedArg.inputName : "";
            std::string inputBlockId;

            if (provided.isArray()) {
                std::vector<PB> innerBlocks;
                const JsonArray& pArr = provided.asArray();
                if (!pArr.empty() && pArr[0].isArray()) {
                    innerBlocks = parseBlockList(provided, ctx, getVarId, &expectedArg);
                } else {
                    PB ib;
                    if (parseBlock(provided, ctx, getVarId, &expectedArg, ib))
                        innerBlocks.push_back(std::move(ib));
                }
                if (!innerBlocks.empty()) {
                    for (size_t j = 0; j < innerBlocks.size(); ++j) {
                        innerBlocks[j].block.parent =
                            j == 0 ? out.block.id : innerBlocks[j - 1].block.id;
                    }
                    inputBlockId = innerBlocks[0].block.id;
                    for (PB& b : innerBlocks) out.children.push_back(std::move(b));
                }
                shadowObscured = true;
            }

            const char* inputOpC = expectedArg.inputOp;
            if (!inputOpC || std::strcmp(inputOpC, "boolean") == 0 ||
                std::strcmp(inputOpC, "substack") == 0) {
                out.block.inputs[inputName] = encodeInput(inputBlockId, "");
                continue;
            }
            const std::string inputOp = inputOpC;
            std::string fieldName = inputName;
            JsonValue fieldValue = provided;
            if (inputOp == "math_number" || inputOp == "math_whole_number" ||
                inputOp == "math_positive_number" || inputOp == "math_integer" ||
                inputOp == "math_angle") {
                fieldName = "NUM";
                if (shadowObscured) fieldValue = JsonValue(10.0);
            } else if (inputOp == "text") {
                fieldName = "TEXT";
                if (shadowObscured) fieldValue = JsonValue(std::string());
            } else if (inputOp == "colour_picker") {
                fieldName = "COLOUR";
                if (shadowObscured) {
                    fieldValue = JsonValue(std::string("#990000"));
                } else {
                    char buf[16];
                    uint32_t c = provided.isNumber()
                                     ? uint32_t(int64_t(provided.asNumber()))
                                     : 0;
                    std::snprintf(buf, sizeof(buf), "#%06x", c & 0xFFFFFFu);
                    fieldValue = JsonValue(std::string(buf));
                }
            } else if (inputOp == "event_broadcast_menu") {
                fieldName = "BROADCAST_OPTION";
                if (shadowObscured) fieldValue = JsonValue(std::string());
            } else if (inputOp == "sensing_of_object_menu") {
                if (shadowObscured) fieldValue = JsonValue(std::string("_stage_"));
                else if (fieldValue.asString() == "Stage")
                    fieldValue = JsonValue(std::string("_stage_"));
            } else if (inputOp == "note") {
                if (shadowObscured) fieldValue = JsonValue(60.0);
            } else if (inputOp == "music.menu.DRUM") {
                if (shadowObscured) fieldValue = JsonValue(1.0);
            } else if (inputOp == "music.menu.INSTRUMENT") {
                if (shadowObscured) fieldValue = JsonValue(1.0);
            } else if (inputOp == "videoSensing.menu.ATTRIBUTE") {
                if (shadowObscured) fieldValue = JsonValue(std::string("motion"));
            } else if (inputOp == "videoSensing.menu.SUBJECT") {
                if (shadowObscured) fieldValue = JsonValue(std::string("this sprite"));
            } else if (inputOp == "videoSensing.menu.VIDEO_STATE") {
                if (shadowObscured) fieldValue = JsonValue(std::string("on"));
            } else if (shadowObscured) {
                fieldValue = JsonValue(std::string());
            }

            PB shadow;
            shadow.block.id = inputUid;
            shadow.block.opcode = inputOp;
            shadow.block.shadow = true;
            shadow.block.parent = out.block.id;
            std::string fieldId;
            JsonValue fv = sb2FieldValue(fieldValue);
            if (inputOp == "event_broadcast_menu")
                fieldId = ctx.addBroadcastMsg(toDisplayString(fieldValue));
            shadow.block.fields[fieldName] = fieldArrayOf(fv, fieldId);
            out.children.push_back(std::move(shadow));

            const std::string blk = inputBlockId.empty() ? inputUid : inputBlockId;
            out.block.inputs[inputName] = encodeInput(blk, inputUid);
        } else if (expectedArg.type &&
                   std::strcmp(expectedArg.type, "field") == 0) {
            const std::string fieldName = expectedArg.fieldName ? expectedArg.fieldName : "";
            JsonValue fv = sb2FieldValue(provided);
            std::string fieldId;
            if (fieldName == "CURRENTMENU") {
                std::string v = upperAscii(toDisplayString(provided));
                if (v == "day of week") v = "DAYOFWEEK";
                else if (provided.isString() && provided.asString() == "day of week")
                    v = "DAYOFWEEK";
                fv = JsonValue(v);
            }
            if (fieldName == "VARIABLE") {
                fieldId = getVarId(toDisplayString(provided), kScalarType);
            } else if (fieldName == "LIST") {
                fieldId = getVarId(toDisplayString(provided), kListType);
            } else if (fieldName == "BROADCAST_OPTION") {
                fieldId = ctx.addBroadcastMsg(toDisplayString(provided));
            }
            out.block.fields[fieldName] = fieldArrayOf(fv, fieldId);
        }
    }

    // 新メニューを持つブロックのフィールド追加（sb2.cpp と同一）
    if (oldOpcode == "comeToFront") {
        out.block.fields["FRONT_BACK"] = fieldArrayOf(JsonValue(std::string("front")), "");
    } else if (oldOpcode == "goBackByLayers:") {
        out.block.fields["FORWARD_BACKWARD"] =
            fieldArrayOf(JsonValue(std::string("backward")), "");
    } else if (oldOpcode == "backgroundIndex" || oldOpcode == "costumeIndex") {
        out.block.fields["NUMBER_NAME"] = fieldArrayOf(JsonValue(std::string("number")), "");
    } else if (oldOpcode == "sceneName" || oldOpcode == "costumeName") {
        out.block.fields["NUMBER_NAME"] = fieldArrayOf(JsonValue(std::string("name")), "");
    }

    // ミューテーション
    if (oldOpcode == "stopScripts") {
        const std::string opt = arr.size() > 1 ? arr[1].asString() : "";
        if (opt == "other scripts in sprite" || opt == "other scripts in stage") {
            Sb3Mutation m;
            m.tag_name = "mutation";
            m.has_next = true;
            m.raw["tagName"] = JsonValue(std::string("mutation"));
            m.raw["hasnext"] = JsonValue(std::string("true"));
            out.block.mutation = std::move(m);
        }
    } else if (oldOpcode == "procDef") {
        const std::string procCode = arr.size() > 1 ? arr[1].asString() : "";
        const std::string inputUid = ctx.nextUid();
        out.block.inputs["custom_block"] = encodeInput(inputUid, inputUid);

        PB proto;
        proto.block.id = inputUid;
        proto.block.opcode = "procedures_prototype";
        proto.block.shadow = true;
        proto.block.parent = out.block.id;
        Sb3Mutation m;
        m.tag_name = "mutation";
        m.proccode = procCode;
        if (arr.size() > 2 && arr[2].isArray()) {
            for (const JsonValue& e : arr[2].asArray())
                m.argument_names.push_back(e.isString() ? e.asString() : std::string());
        }
        m.argument_ids = sb2ProcedureArgIds(procCode);
        if (arr.size() > 3 && arr[3].isArray()) {
            for (const JsonValue& e : arr[3].asArray()) {
                if (e.isNumber()) m.argument_defaults.push_back(cast::numberToString(e.asNumber()));
                else if (e.isBool()) m.argument_defaults.push_back(e.asBool() ? "true" : "false");
                else if (e.isString()) m.argument_defaults.push_back(e.asString());
                else m.argument_defaults.push_back(std::string());
            }
        }
        m.warp = arr.size() > 4 && arr[4].isBool() && arr[4].asBool();
        auto strArrJson = [](const std::vector<std::string>& v) {
            JsonArray a;
            for (const std::string& s : v) a.push_back(JsonValue(s));
            return jsonStringify(JsonValue(std::move(a)));
        };
        m.raw["tagName"] = JsonValue(std::string("mutation"));
        m.raw["proccode"] = JsonValue(procCode);
        m.raw["argumentnames"] = JsonValue(strArrJson(m.argument_names));
        m.raw["argumentids"] = JsonValue(strArrJson(m.argument_ids));
        m.raw["argumentdefaults"] = JsonValue(strArrJson(m.argument_defaults));
        m.raw["warp"] = JsonValue(std::string(m.warp ? "true" : "false"));
        proto.block.mutation = std::move(m);
        out.children.push_back(std::move(proto));
    } else if (oldOpcode == "call") {
        const std::string procCode = arr.size() > 1 ? arr[1].asString() : "";
        Sb3Mutation m;
        m.tag_name = "mutation";
        m.proccode = procCode;
        m.argument_ids = sb2ProcedureArgIds(procCode);
        JsonArray a;
        for (const std::string& s : m.argument_ids) a.push_back(JsonValue(s));
        m.raw["tagName"] = JsonValue(std::string("mutation"));
        m.raw["proccode"] = JsonValue(procCode);
        m.raw["argumentids"] = JsonValue(jsonStringify(JsonValue(std::move(a))));
        out.block.mutation = std::move(m);
    } else if (oldOpcode == "getParam") {
        std::string returnCode = arr.size() > 2 ? arr[2].asString() : "r";
        if (!parentExpectedArg) {
            // no-op
        } else if (parentExpectedArg->inputOp &&
                   std::strcmp(parentExpectedArg->inputOp, "boolean") == 0 &&
                   returnCode != "b") {
            returnCode = "b";
        }
        out.block.opcode = returnCode == "b" ? "argument_reporter_boolean"
                                             : "argument_reporter_string_number";
    }
    return true;
}

void flattenInto(std::map<std::string, Sb3Block>& outBlocks, std::vector<PB>& pbs) {
    for (PB& pb : pbs) {
        std::string id = pb.block.id;
        outBlocks[id] = std::move(pb.block);
        flattenInto(outBlocks, pb.children);
    }
}

std::string dataFormatFromMd5(const std::string& md5) {
    size_t dot = md5.rfind('.');
    if (dot != std::string::npos && dot + 1 < md5.size()) return md5.substr(dot + 1);
    return "png";
}

bool hasId(const std::vector<Sb3Variable>& vars, const std::string& id) {
    for (const Sb3Variable& v : vars)
        if (v.id == id) return true;
    return false;
}
bool hasListId(const std::vector<Sb3List>& lists, const std::string& id) {
    for (const Sb3List& v : lists)
        if (v.id == id) return true;
    return false;
}

// parseScratchObject 相当。project.targets への index を返す（失敗時 nullopt）。
std::optional<size_t> parseScratchObject(Sb2Ctx& ctx, const JsonValue& object,
                                         bool topLevel, Sb3Project& project) {
    if (!object.isObject() || !object.has("objName")) return std::nullopt;

    std::string objName = object.get("objName").asString();
    if (topLevel && objName != "Stage") {
        ctx.stageOrigName = objName;
        objName = "Stage";
    }
    // 変数 id の基底。xyo-cpp では生成済み target id を使うが、AST では
    // 決定的な名前（ステージなら "Stage"、スプライトなら名前）を使う。
    const std::string targetId = objName;

    Sb3Target t;
    t.is_stage = topLevel;
    t.name = objName;

    if (object.get("costumes").isArray()) {
        for (const JsonValue& c : object.get("costumes").asArray()) {
            if (!c.isObject()) continue;
            Sb3Costume costume;
            costume.name = c.get("costumeName").asString();
            costume.md5ext = c.get("baseLayerMD5").asString();
            costume.asset_id = costume.md5ext;
            costume.bitmap_resolution = c.get("bitmapResolution").isNumber()
                                            ? c.get("bitmapResolution").asNumber()
                                            : 1.0;
            costume.rotation_center_x = c.get("rotationCenterX").asNumber();
            costume.rotation_center_y = c.get("rotationCenterY").asNumber();
            costume.data_format = dataFormatFromMd5(costume.md5ext);
            t.costumes.push_back(std::move(costume));
        }
    }
    if (object.get("sounds").isArray()) {
        for (const JsonValue& s : object.get("sounds").asArray()) {
            if (!s.isObject()) continue;
            Sb3Sound sound;
            sound.name = s.get("soundName").asString();
            sound.md5ext = s.get("md5").asString();
            sound.asset_id = sound.md5ext;
            sound.rate = s.get("rate").asNumber();
            sound.sample_count = s.get("sampleCount").asNumber();
            sound.data_format = dataFormatFromMd5(sound.md5ext);
            t.sounds.push_back(std::move(sound));
        }
    }

    VarIdGetter getVarId{ctx, targetId, topLevel};

    if (object.get("variables").isArray()) {
        for (const JsonValue& var : object.get("variables").asArray()) {
            if (!var.isObject()) continue;
            const std::string name = var.get("name").asString();
            Sb3Variable v;
            v.id = getVarId(name, kScalarType);
            v.name = name;
            v.is_cloud = var.get("isPersistent").asBool() && topLevel;
            v.value = sb2FieldValue(var.get("value"));
            if (!hasId(t.variables, v.id)) t.variables.push_back(std::move(v));
        }
    }

    if (object.get("scripts").isArray()) {
        for (const JsonValue& script : object.get("scripts").asArray()) {
            if (!script.isArray()) continue;
            const JsonArray& s = script.asArray();
            if (s.size() < 3 || !s[2].isArray()) continue;
            std::vector<PB> parsed = parseBlockList(s[2], ctx, getVarId, nullptr);
            if (!parsed.empty()) {
                parsed[0].block.x = s[0].asNumber() * 1.5;
                parsed[0].block.y = s[1].asNumber() * 2.2;
                parsed[0].block.top_level = true;
                parsed[0].block.parent.reset();
            }
            flattenInto(t.blocks, parsed);
        }
    }

    // stage/sprite 固有ブロック変換
    for (auto& [id, b] : t.blocks) {
        (void)id;
        if (topLevel && b.opcode == "event_whenthisspriteclicked")
            b.opcode = "event_whenstageclicked";
        else if (!topLevel && b.opcode == "event_whenstageclicked")
            b.opcode = "event_whenthisspriteclicked";
    }

    if (object.get("lists").isArray()) {
        for (const JsonValue& list : object.get("lists").asArray()) {
            if (!list.isObject()) continue;
            const std::string name = list.get("listName").asString();
            Sb3List v;
            v.id = getVarId(name, kListType);
            v.name = name;
            if (list.get("contents").isArray()) {
                for (const JsonValue& e : list.get("contents").asArray())
                    v.values.push_back(sb2FieldValue(e));
            }
            if (!hasListId(t.lists, v.id)) t.lists.push_back(std::move(v));
        }
    }

    if (object.has("scratchX")) t.x = object.get("scratchX").asNumber();
    if (object.has("scratchY")) t.y = object.get("scratchY").asNumber();
    if (object.has("direction")) {
        const double dd = object.get("direction").asNumber();
        t.direction = dd - std::floor((dd + 179) / 360) * 360;
    }
    if (object.has("isDraggable")) t.draggable = object.get("isDraggable").asBool();
    if (object.has("scale")) t.size = object.get("scale").asNumber() * 100;
    if (object.has("visible")) t.visible = object.get("visible").asBool();
    if (object.has("currentCostumeIndex")) {
        double n = std::floor(object.get("currentCostumeIndex").asNumber());
        int hi = int(t.costumes.size()) - 1;
        int cur = int(std::min(std::max(n, 0.0), double(hi)));
        t.current_costume = cur < 0 ? 0 : cur;
    }
    if (object.has("rotationStyle")) {
        const std::string rs = object.get("rotationStyle").asString();
        t.rotation_style = rs == "none"       ? "don't rotate"
                           : rs == "leftRight" ? "left-right"
                                               : "all around";
    }
    if (object.has("tempoBPM")) t.tempo = object.get("tempoBPM").asNumber();
    if (object.has("videoAlpha"))
        t.video_transparency = 100 - 100 * object.get("videoAlpha").asNumber();
    if (object.has("info") && object.get("info").isObject() &&
        object.get("info").has("videoOn"))
        t.video_state = object.get("info").get("videoOn").asBool() ? "on" : "off";

    double po = std::numeric_limits<double>::quiet_NaN();
    if (object.has("indexInLibrary")) po = object.get("indexInLibrary").asNumber();

    size_t index = project.targets.size();
    project.targets.push_back(std::move(t));
    ctx.paneOrder.emplace_back(index, po);
    return index;
}

void parseMonitorObject(Sb2Ctx& ctx, const JsonValue& object, Sb3Project& project) {
    std::string cmd = object.get("cmd").asString();
    JsonValue param = object.get("param");
    if (cmd.empty() && object.has("listName")) {
        cmd = "contentsOfList:";
        param = object.get("listName");
    }
    Sb2BlockSpec spec = normalizeSb2OpSpec(cmd, nullptr);
    if (!spec.opcode) return;
    const std::string opcode = spec.opcode;

    std::string extId;
    {
        size_t us = opcode.find('_');
        if (us != std::string::npos) extId = opcode.substr(0, us);
    }
    static const std::unordered_set<std::string> kCoreExt = {
        "argument", "control", "data", "event", "looks", "math",
        "motion", "operator", "procedures", "sensing", "sound"};
    if (extId == "videoSensing") return;
    if (!extId.empty() && kCoreExt.count(extId) == 0 &&
        !object.get("visible").asBool())
        return;

    Sb3Target* target = nullptr;
    if (!object.has("target")) {
        const std::string listName = toDisplayString(object.get("listName"));
        for (Sb3Target& t : project.targets) {
            bool found = false;
            for (const Sb3List& l : t.lists)
                if (l.name == listName) { found = true; break; }
            if (found) { target = &t; break; }
        }
    }
    if (!target) {
        std::string tname = toDisplayString(object.get("target"));
        if (!ctx.stageOrigName.empty() && tname == ctx.stageOrigName) tname = "Stage";
        for (Sb3Target& t : project.targets)
            if (t.name == tname) { target = &t; break; }
    }
    if (!target) return;

    VarIdGetter getVarId{ctx, target->name, false};
    JsonArray blkArr;
    blkArr.push_back(JsonValue(cmd));
    blkArr.push_back(param);
    JsonValue blkJson(blkArr);
    PB pb;
    if (!parseBlock(blkJson, ctx, getVarId, nullptr, pb)) return;

    if (cmd == "getVar:") {
        pb.block.id = getVarId(toDisplayString(param), kScalarType);
    } else if (cmd == "contentsOfList:") {
        pb.block.id = getVarId(toDisplayString(param), kListType);
    } else {
        pb.block.id = pb.block.opcode;
    }

    JsonObject mon;
    mon["id"] = JsonValue(pb.block.id);
    mon["opcode"] = JsonValue(opcode);
    JsonObject params;
    for (const auto& [k, fval] : pb.block.fields) {
        if (fval.isArray() && !fval.asArray().empty()) {
            const JsonValue& pv = fval.asArray()[0];
            if (pv.isNumber() || pv.isString()) params[k] = pv;
        }
    }
    mon["params"] = JsonValue(std::move(params));
    mon["spriteName"] = JsonValue(target->is_stage ? std::string() : target->name);
    mon["targetId"] = JsonValue(target->is_stage ? std::string() : target->name);
    double m = object.get("mode").asNumber();
    mon["mode"] = JsonValue(std::string(m == 2 ? "large" : m == 3 ? "slider" : "default"));
    mon["sliderMin"] = JsonValue(object.get("sliderMin").asNumber());
    mon["sliderMax"] = JsonValue(object.get("sliderMax").asNumber());
    mon["isDiscrete"] = JsonValue(!object.has("isDiscrete") ||
                                   object.get("isDiscrete").asBool());
    mon["x"] = JsonValue(object.get("x").asNumber());
    mon["y"] = JsonValue(object.get("y").asNumber());
    mon["width"] = JsonValue(object.get("width").asNumber());
    mon["height"] = JsonValue(object.get("height").asNumber());
    mon["visible"] = JsonValue(object.get("visible").asBool());
    project.monitors.push_back(JsonValue(std::move(mon)));
}

void setErr(std::string* err, const std::string& msg) {
    if (err) *err = msg;
}

} // namespace

JsonValue sb2FieldValue(const JsonValue& v) {
    if (v.isNumber() || v.isBool() || v.isString()) return v;
    return JsonValue(std::string());
}

std::vector<Sb2ArgSpec> parseSb2ProcedureArgMap(const std::string& procCode) {
    std::vector<Sb2ArgSpec> argMap;
    argMap.push_back({nullptr, nullptr, nullptr, nullptr, nullptr}); // [0]=op
    static std::deque<std::string> names; // c_str 安定性のため（sb2.cpp と同方式）
    int inputCount = 0;
    std::vector<size_t> bounds;
    for (size_t i = 0; i + 2 < procCode.size(); ++i) {
        char c = procCode[i];
        if (!(c >= '0' && c <= '9') && procCode[i + 1] == '%' &&
            (procCode[i + 2] == 'n' || procCode[i + 2] == 's' ||
             procCode[i + 2] == 'b')) {
            bounds.push_back(i);
        }
    }
    for (size_t bi = 0; bi <= bounds.size(); ++bi) {
        size_t lo = bi == 0 ? 0 : bounds[bi - 1];
        size_t hi = bi == bounds.size() ? procCode.size() : bounds[bi];
        std::string part = procCode.substr(lo, hi - lo);
        size_t a = part.find_first_not_of(" \t\r\n");
        size_t b = part.find_last_not_of(" \t\r\n");
        if (a == std::string::npos) continue;
        part = part.substr(a, b - a + 1);
        if (part.empty() || part[0] != '%' || part.size() < 2) continue;
        Sb2ArgSpec arg{};
        arg.type = "input";
        names.push_back("input" + std::to_string(inputCount++));
        arg.inputName = names.back().c_str();
        char t = part[1];
        arg.inputOp = t == 'n' ? "math_number" : t == 's' ? "text" : t == 'b' ? "boolean" : nullptr;
        argMap.push_back(arg);
    }
    return argMap;
}

std::vector<std::string> sb2ProcedureArgIds(const std::string& procCode) {
    std::vector<std::string> out;
    for (const Sb2ArgSpec& a : parseSb2ProcedureArgMap(procCode))
        if (a.inputName) out.push_back(a.inputName);
    return out;
}

std::string sb2ProcedureArgIdsJson(const std::string& procCode) {
    JsonArray a;
    for (const std::string& s : sb2ProcedureArgIds(procCode)) a.push_back(JsonValue(s));
    return jsonStringify(JsonValue(std::move(a)));
}

Sb2BlockSpec normalizeSb2OpSpec(const std::string& oldOpcode,
                                const JsonValue* block) {
    if (oldOpcode == "whenSensorGreaterThan") {
        const JsonValue* sensor = nullptr;
        static const JsonValue kEmpty;
        sensor = (block && block->isArray() && block->asArray().size() > 1)
                     ? &block->asArray()[1]
                     : &kEmpty;
        if (sensor->asString() == "video motion") {
            return {"videoSensing_whenMotionGreaterThan",
                    {{nullptr, nullptr, nullptr, nullptr, nullptr},
                     {"input", "math_number", "REFERENCE", nullptr, nullptr}}};
        }
        return {"event_whengreaterthan",
                {{"field", nullptr, nullptr, "WHENGREATERTHANMENU", nullptr},
                 {"input", "math_number", "VALUE", nullptr, nullptr}}};
    }
    auto it = sb2SpecMap().find(oldOpcode);
    if (it == sb2SpecMap().end()) return {nullptr, {}};
    Sb2BlockSpec spec = it->second;
    if (oldOpcode == "call") {
        std::string procCode;
        if (block && block->isArray() && block->asArray().size() > 1)
            procCode = block->asArray()[1].asString();
        spec.argMap = parseSb2ProcedureArgMap(procCode);
    }
    return spec;
}

std::optional<Sb3Project> parseSb2Json(const JsonValue& root, std::string name,
                                       std::string* err) {
    if (!root.isObject()) {
        setErr(err, "sb2: project.json root is not an object");
        return std::nullopt;
    }
    if (!isSb2Json(root)) {
        setErr(err, "sb2: not an SB2 project.json (no objName/children, or has targets)");
        return std::nullopt;
    }
    Sb2Ctx ctx;
    ctx.emptyMsgName = ctx.nextUid();

    Sb3Project project;
    project.name = name;
    project.raw_json = root;

    std::vector<const JsonValue*> monitorObjects;
    std::vector<const JsonValue*> spriteObjects;
    if (root.get("children").isArray()) {
        for (const JsonValue& child : root.get("children").asArray()) {
            if (child.isObject() && child.has("objName"))
                spriteObjects.push_back(&child);
            else if (child.isObject())
                monitorObjects.push_back(&child);
        }
    }

    auto stageIdx = parseScratchObject(ctx, root, true, project);
    if (!stageIdx) {
        setErr(err, "sb2: no stage");
        return std::nullopt;
    }
    for (const JsonValue* c : spriteObjects) parseScratchObject(ctx, *c, false, project);

    // 空ブロードキャストメッセージ名の付け替え（sb2.cpp の loadSb2 と同一）
    {
        auto it = ctx.broadcastMsgMap.find(ctx.emptyMsgName);
        if (it != ctx.broadcastMsgMap.end()) {
            int idx = 1;
            std::string fresh;
            for (;;) {
                fresh = "message" + std::to_string(idx);
                if (!ctx.broadcastMsgMap.count(fresh)) break;
                ++idx;
            }
            std::string oldId = it->second;
            ctx.broadcastMsgMap.erase(it);
            ctx.broadcastMsgMap[fresh] = oldId;
            for (Sb3Target& t : project.targets) {
                for (auto& [bid, b] : t.blocks) {
                    (void)bid;
                    for (auto& [fname, fval] : b.fields) {
                        if (fname == "BROADCAST_OPTION" && fval.isArray() &&
                            !fval.asArray().empty() && fval.asArray()[0].isString() &&
                            fval.asArray()[0].asString().empty()) {
                            fval.arrayRef()[0] = JsonValue(fresh);
                        }
                    }
                }
            }
        }
        Sb3Target& stage = project.targets[*stageIdx];
        for (const auto& [bname, bid] : ctx.broadcastMsgMap) {
            if (!stage.broadcasts.count(bid)) stage.broadcasts[bid] = bname;
        }
    }

    for (const JsonValue* m : monitorObjects) parseMonitorObject(ctx, *m, project);

    // pane 順（indexInLibrary）へ並び替える。NaN は常に false → 元順序維持。
    {
        std::vector<size_t> order;
        order.reserve(ctx.paneOrder.size());
        for (const auto& [idx, po] : ctx.paneOrder) {
            (void)po;
            order.push_back(idx);
        }
        std::vector<double> paneOf(project.targets.size(),
                                   std::numeric_limits<double>::quiet_NaN());
        for (const auto& [idx, po] : ctx.paneOrder)
            if (idx < paneOf.size()) paneOf[idx] = po;
        std::stable_sort(order.begin(), order.end(),
                         [&](size_t a, size_t b) { return paneOf[a] < paneOf[b]; });
        std::vector<Sb3Target> reordered;
        reordered.reserve(order.size());
        for (size_t idx : order) reordered.push_back(std::move(project.targets[idx]));
        project.targets = std::move(reordered);
    }

    if (root.get("meta").isObject() || root.get("meta").isArray())
        project.meta = root.get("meta");
    return project;
}

std::optional<Sb2Project> parseSb2Project(const JsonValue& root, std::string name,
                                          std::string* err) {
    auto project = parseSb2Json(root, name, err);
    if (!project) return std::nullopt;
    Sb2Project out;
    out.name = project->name;
    out.raw_json = root;
    out.project = std::move(*project);
    return out;
}

} // namespace xyo::mir
