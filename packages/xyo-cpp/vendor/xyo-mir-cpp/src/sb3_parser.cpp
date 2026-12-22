// xyo-mir: SB3 (project.json) → Sb3Project AST。
// 対応規則は packages/xyo-mir/src/parser/sb3.rs（Rust）と
// packages/xyo-cpp/src/load/sb3.cpp の両方に合わせている。
#include "xyo_mir/sb3_parser.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <utility>

#include "xyo_mir/cast.hpp"
#include "xyo_mir/sb2_parser.hpp"

namespace xyo::mir {

namespace {

void setErr(std::string* err, const std::string& msg) {
    if (err) *err = msg;
}

std::string strOr(const JsonValue& obj, const char* key, const char* fallback) {
    const JsonValue& v = obj.get(key);
    return v.isString() ? v.asString() : std::string(fallback);
}

double numOr(const JsonValue& obj, const char* key, double fallback) {
    const JsonValue& v = obj.get(key);
    return v.isNumber() ? v.asNumber() : fallback;
}

// sb3.cpp の asBool 相当（bool でなければ false）。
bool boolOr(const JsonValue& obj, const char* key) { return obj.get(key).asBool(); }

// mutation の warp / hasnext は bool または文字列 "true" のどちらでも来る。
bool boolOrTrueString(const JsonValue& v) {
    if (v.isBool()) return v.asBool();
    if (v.isString()) return v.asString() == "true";
    return false;
}

std::string jsonScalarToString(const JsonValue& v) {
    if (v.isString()) return v.asString();
    if (v.isNumber()) return cast::numberToString(v.asNumber());
    if (v.isBool()) return v.asBool() ? "true" : "false";
    return jsonStringify(v);
}

// argumentids / argumentnames / argumentdefaults は JSON 文字列化された
// 配列（"argumentids": "[\"input0\"]"）で来る。実際の配列でも受理する。
std::vector<std::string> mutationStringArray(const JsonValue& mut,
                                             const char* key) {
    std::vector<std::string> out;
    const JsonValue& v = mut.get(key);
    JsonValue parsed;
    const JsonValue* arr = nullptr;
    if (v.isString()) {
        parsed = jsonParse(v.asString());
        if (parsed.isArray()) arr = &parsed;
    } else if (v.isArray()) {
        arr = &v;
    }
    if (!arr) return out;
    for (const JsonValue& e : arr->asArray()) out.push_back(jsonScalarToString(e));
    return out;
}

Sb3Mutation parseMutation(const JsonValue& m) {
    Sb3Mutation mut;
    mut.raw = m.asObject();
    mut.proccode = strOr(m, "proccode", "");
    mut.warp = boolOrTrueString(m.get("warp"));
    mut.argument_ids = mutationStringArray(m, "argumentids");
    mut.argument_names = mutationStringArray(m, "argumentnames");
    mut.argument_defaults = mutationStringArray(m, "argumentdefaults");
    mut.tag_name = strOr(m, "tagName", "mutation");
    if (mut.tag_name.empty()) mut.tag_name = "mutation";
    // sb3.cpp の control_stop 補正（hasnext）はランタイム側の互換処理なので
    // ここでは保存済みの値だけを見る。
    mut.has_next = boolOrTrueString(m.get("hasnext"));
    return mut;
}

// プリミティブ型コード → (opcode, fieldName)。sb3.cpp の
// deserializeInputDesc / directPrimitive と同じ表。
bool primitiveInfo(double code, const char*& opcode, const char*& fieldName) {
    switch (int(code)) {
    case 4: opcode = "math_number"; fieldName = "NUM"; return true;
    case 5: opcode = "math_positive_number"; fieldName = "NUM"; return true;
    case 6: opcode = "math_whole_number"; fieldName = "NUM"; return true;
    case 7: opcode = "math_integer"; fieldName = "NUM"; return true;
    case 8: opcode = "math_angle"; fieldName = "NUM"; return true;
    case 9: opcode = "colour_picker"; fieldName = "COLOUR"; return true;
    case 10: opcode = "text"; fieldName = "TEXT"; return true;
    case 11: opcode = "event_broadcast_menu"; fieldName = "BROADCAST_OPTION"; return true;
    case 12: opcode = "data_variable"; fieldName = "VARIABLE"; return true;
    case 13: opcode = "data_listcontents"; fieldName = "LIST"; return true;
    default: return false;
    }
}

Sb3Block parseArrayBlock(const std::string& id, const JsonArray& arr) {
    Sb3Block b;
    b.id = id;
    b.is_top_level_array = true;
    b.top_level_array = arr;
    if (arr.empty()) return b;
    const char* opcode = nullptr;
    const char* fieldName = nullptr;
    const int code = int(arr[0].asNumber());
    if (!primitiveInfo(arr[0].asNumber(), opcode, fieldName)) return b;
    b.opcode = opcode;
    if (arr.size() > 1) {
        JsonArray field;
        field.push_back(arr[1]);
        if (arr.size() > 2 && arr[2].isString()) field.push_back(arr[2]);
        b.fields[fieldName] = JsonValue(field);
    }
    // VAR/LIST の旧形式トップレベル配置 [code, name, id, x, y]
    if ((code == 12 || code == 13) && arr.size() > 3) {
        b.top_level = true;
        b.x = arr[3].asNumber();
        b.y = arr.size() > 4 ? arr[4].asNumber() : 0.0;
    }
    return b;
}

Sb3Block parseObjectBlock(const std::string& id, const JsonValue& obj) {
    Sb3Block b;
    b.id = id;
    b.opcode = strOr(obj, "opcode", "");
    if (obj.get("next").isString()) b.next = obj.get("next").asString();
    if (obj.get("parent").isString()) b.parent = obj.get("parent").asString();
    b.shadow = boolOr(obj, "shadow");
    b.top_level = boolOr(obj, "topLevel");
    b.x = numOr(obj, "x", 0.0);
    b.y = numOr(obj, "y", 0.0);
    if (obj.get("inputs").isObject())
        for (const auto& [k, v] : obj.get("inputs").asObject()) b.inputs[k] = v;
    if (obj.get("fields").isObject())
        for (const auto& [k, v] : obj.get("fields").asObject()) b.fields[k] = v;
    if (obj.get("mutation").isObject()) b.mutation = parseMutation(obj.get("mutation"));
    return b;
}

Sb3Costume parseCostume(const JsonValue& c) {
    Sb3Costume out;
    out.name = strOr(c, "name", "");
    out.asset_id = strOr(c, "assetId", "");
    out.data_format = strOr(c, "dataFormat", "");
    if (out.data_format.empty()) out.data_format = "png";
    out.md5ext = c.has("md5ext") ? c.get("md5ext").asString()
                                : out.asset_id + "." + out.data_format;
    out.bitmap_resolution =
        c.get("bitmapResolution").isNumber() ? c.get("bitmapResolution").asNumber() : 1.0;
    out.rotation_center_x = numOr(c, "rotationCenterX", 0.0);
    out.rotation_center_y = numOr(c, "rotationCenterY", 0.0);
    return out;
}

Sb3Sound parseSound(const JsonValue& s) {
    Sb3Sound out;
    out.name = strOr(s, "name", "");
    out.asset_id = strOr(s, "assetId", "");
    out.data_format = strOr(s, "dataFormat", "");
    out.md5ext = strOr(s, "md5ext", "");
    if (out.md5ext.empty()) out.md5ext = out.asset_id + "." + out.data_format;
    out.rate = numOr(s, "rate", 0.0);
    out.sample_count = numOr(s, "sampleCount", 0.0);
    return out;
}

Sb3Target parseTarget(const JsonValue& t) {
    Sb3Target out;
    out.is_stage = boolOr(t, "isStage");
    out.name = t.get("name").isString() ? t.get("name").asString() : "Target";

    if (t.get("variables").isObject()) {
        for (const auto& [id, entry] : t.get("variables").asObject()) {
            if (!entry.isArray()) continue;
            const JsonArray& a = entry.asArray();
            Sb3Variable var;
            var.id = id;
            var.name = !a.empty() && a[0].isString() ? a[0].asString() : "";
            var.value = a.size() > 1 ? a[1] : JsonValue(0.0);
            var.is_cloud = a.size() > 2 && a[2].isBool() && a[2].asBool();
            out.variables.push_back(std::move(var));
        }
    }
    if (t.get("lists").isObject()) {
        for (const auto& [id, entry] : t.get("lists").asObject()) {
            if (!entry.isArray()) continue;
            const JsonArray& a = entry.asArray();
            Sb3List list;
            list.id = id;
            list.name = !a.empty() && a[0].isString() ? a[0].asString() : "";
            if (a.size() > 1 && a[1].isArray()) list.values = a[1].asArray();
            out.lists.push_back(std::move(list));
        }
    }
    if (t.get("broadcasts").isObject()) {
        for (const auto& [id, v] : t.get("broadcasts").asObject())
            if (v.isString()) out.broadcasts[id] = v.asString();
    }
    if (t.get("blocks").isObject()) {
        for (const auto& [id, v] : t.get("blocks").asObject()) {
            if (v.isArray()) {
                out.blocks[id] = parseArrayBlock(id, v.asArray());
            } else if (v.isObject()) {
                out.blocks[id] = parseObjectBlock(id, v);
            }
        }
    }
    if (t.get("comments").isObject()) {
        for (const auto& [id, v] : t.get("comments").asObject()) out.comments[id] = v;
    }

    if (t.get("costumes").isArray())
        for (const JsonValue& c : t.get("costumes").asArray())
            if (c.isObject()) out.costumes.push_back(parseCostume(c));
    if (t.get("sounds").isArray())
        for (const JsonValue& s : t.get("sounds").asArray())
            if (s.isObject()) out.sounds.push_back(parseSound(s));

    out.volume = numOr(t, "volume", 100.0);
    out.layer_order = int(numOr(t, "layerOrder", 0.0));
    out.x = numOr(t, "x", 0.0);
    out.y = numOr(t, "y", 0.0);
    out.size = numOr(t, "size", 100.0);
    out.direction = numOr(t, "direction", 90.0);
    out.visible = t.has("visible") ? t.get("visible").asBool() : true;
    out.draggable = boolOr(t, "draggable");
    if (t.get("rotationStyle").isString())
        out.rotation_style = t.get("rotationStyle").asString();
    out.current_costume = int(numOr(t, "currentCostume", 0.0));
    out.tempo = numOr(t, "tempo", 60.0);
    out.video_transparency = numOr(t, "videoTransparency", 50.0);
    if (t.get("videoState").isString()) out.video_state = t.get("videoState").asString();
    out.text_to_speech_language = strOr(t, "textToSpeechLanguage", "");
    return out;
}

// TurboWarp のプロジェクトオプション。sb3.cpp の applyTwProjectOptions と
// 同じ規則（コメント行末の " // _twconfig_"、最初に見つかったものだけ）。
Sb3TwOptions parseTwOptions(const JsonValue& root, const std::vector<Sb3Target>& targets) {
    (void)root;
    Sb3TwOptions out;
    static constexpr std::string_view kMagic = " // _twconfig_";
    for (const Sb3Target& t : targets) {
        for (const auto& [cid, comment] : t.comments) {
            (void)cid;
            if (!comment.isObject()) continue;
            const std::string& text = comment.get("text").asString();
            if (text.empty() || text.find(kMagic) == std::string::npos) continue;
            std::string_view jsonText;
            size_t pos = 0;
            while (pos <= text.size()) {
                size_t nl = text.find('\n', pos);
                size_t end = nl == std::string::npos ? text.size() : nl;
                std::string_view line(text.data() + pos, end - pos);
                if (line.size() >= kMagic.size() &&
                    line.substr(line.size() - kMagic.size()) == kMagic) {
                    jsonText = line.substr(0, line.size() - kMagic.size());
                    break;
                }
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
            if (jsonText.empty()) continue;
            JsonValue opt = jsonParse(jsonText);
            if (!opt.isObject()) continue;

            if (opt.get("framerate").isNumber())
                out.framerate = opt.get("framerate").asNumber();
            if (opt.get("turbo").isBool()) out.turbo = opt.get("turbo").asBool();
            if (opt.get("interpolation").isBool())
                out.interpolation = opt.get("interpolation").asBool();
            if (opt.get("hqpen").isBool()) out.hqpen = opt.get("hqpen").asBool();

            const JsonValue& ro = opt.get("runtimeOptions");
            if (ro.get("maxClones").isNumber())
                out.max_clones = ro.get("maxClones").asNumber();
            if (ro.get("miscLimits").isBool())
                out.misc_limits = ro.get("miscLimits").asBool();
            if (ro.get("fencing").isBool()) out.fencing = ro.get("fencing").asBool();
            if (ro.get("removeLimits").isBool())
                out.remove_limits = ro.get("removeLimits").asBool();
            if (ro.get("infiniteClones").isBool())
                out.infinite_clones = ro.get("infiniteClones").asBool();
            if (opt.get("removeLimits").isBool())
                out.remove_limits = opt.get("removeLimits").asBool();
            if (opt.get("infiniteClones").isBool())
                out.infinite_clones = opt.get("infiniteClones").asBool();

            auto optNum = [](const JsonValue& v) -> double {
                if (v.isNumber()) return v.asNumber();
                if (v.isString()) return std::strtod(v.asString().c_str(), nullptr);
                return 0.0;
            };
            double w = optNum(opt.get("width"));
            double h = optNum(opt.get("height"));
            if (w > 0) out.width = int(w);
            if (h > 0) out.height = int(h);
            return out; // 最初に見つかった設定コメントのみ
        }
    }
    return out;
}

std::string fileStemOf(const std::string& path) {
    std::string base = path;
    size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
    return base.empty() ? std::string("project") : base;
}

} // namespace

bool isSb2Json(const JsonValue& root) {
    return root.isObject() && !root.has("targets") &&
           (root.has("objName") || root.has("children"));
}

std::optional<Sb3Project> parseSb3Json(const JsonValue& root, std::string name,
                                       std::string* err) {
    if (isSb2Json(root)) return parseSb2Json(root, std::move(name), err);
    if (!root.isObject()) {
        setErr(err, "project.json parse failed: root is not an object");
        return std::nullopt;
    }
    if (!root.get("targets").isArray()) {
        setErr(err, "project.json missing targets array");
        return std::nullopt;
    }
    Sb3Project project;
    project.name = std::move(name);
    project.raw_json = root;
    for (const JsonValue& tv : root.get("targets").asArray()) {
        if (!tv.isObject()) continue;
        project.targets.push_back(parseTarget(tv));
    }
    if (root.get("monitors").isArray()) project.monitors = root.get("monitors").asArray();
    if (root.get("extensions").isArray()) {
        for (const JsonValue& e : root.get("extensions").asArray())
            if (e.isString()) project.extensions.push_back(e.asString());
    }
    if (root.get("extensionURLs").isObject())
        project.extension_urls = root.get("extensionURLs").asObject();
    if (root.get("extensionStorage").isObject())
        project.extension_storage = root.get("extensionStorage").asObject();
    project.meta = root.get("meta");
    project.tw_options = parseTwOptions(root, project.targets);
    return project;
}

namespace {
// jsonParse は失敗時も null を返す。"null" リテラルだけは正常系として扱う。
bool isNullLiteral(std::string_view text) {
    std::string_view t = text;
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t' ||
                          t.front() == '\r' || t.front() == '\n'))
        t.remove_prefix(1);
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t' ||
                          t.back() == '\r' || t.back() == '\n'))
        t.remove_suffix(1);
    return t == "null";
}
} // namespace

std::optional<Sb3Project> parseSb3JsonText(std::string_view text, std::string name,
                                           std::string* err) {
    JsonValue root = jsonParse(text);
    if (root.isNull() && !isNullLiteral(text)) {
        setErr(err, "invalid project.json");
        return std::nullopt;
    }
    return parseSb3Json(root, std::move(name), err);
}

bool extractProjectJsonFromBytes(const uint8_t* data, size_t size,
                                 std::string& outJsonText, bool* wasZip,
                                 std::string* err) {
    if (wasZip) *wasZip = false;
    if (!data || size == 0) {
        setErr(err, "empty input");
        return false;
    }
    const bool looksZip = size >= 4 && data[0] == 'P' && data[1] == 'K';
    if (looksZip) {
        ZipReader zip;
        if (!ZipReader::open(data, size, zip)) {
            setErr(err, "zip open failed");
            return false;
        }
        const ZipEntry* pj = zip.find("project.json");
        if (!pj) {
            setErr(err, "project.json not found in .sb3 archive");
            return false;
        }
        std::vector<uint8_t> jsonData;
        if (!zip.extract(*pj, jsonData)) {
            setErr(err, "project.json extract failed");
            return false;
        }
        outJsonText.assign(reinterpret_cast<const char*>(jsonData.data()),
                           jsonData.size());
        if (wasZip) *wasZip = true;
        return true;
    }
    outJsonText.assign(reinterpret_cast<const char*>(data), size);
    return true;
}

std::optional<Sb3Project> parseSb3Bytes(const uint8_t* data, size_t size,
                                        std::string name, ZipReader* outZip,
                                        std::string* err) {
    std::string jsonText;
    bool wasZip = false;
    if (!extractProjectJsonFromBytes(data, size, jsonText, &wasZip, err))
        return std::nullopt;
    if (wasZip && outZip) ZipReader::open(data, size, *outZip);
    JsonValue root = jsonParse(jsonText);
    if (root.isNull() && !isNullLiteral(jsonText)) {
        setErr(err, "invalid project.json");
        return std::nullopt;
    }
    if (isSb2Json(root)) return parseSb2Json(root, std::move(name), err);
    return parseSb3Json(root, std::move(name), err);
}

std::optional<Sb3Project> parseSb3File(const std::string& path, std::string* err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        setErr(err, "failed to open " + path);
        return std::nullopt;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    if (in.bad()) {
        setErr(err, "failed to read " + path);
        return std::nullopt;
    }
    return parseSb3Bytes(data.data(), data.size(), fileStemOf(path), nullptr, err);
}

} // namespace xyo::mir
