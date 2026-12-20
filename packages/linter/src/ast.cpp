#include "xyo_lint/ast.hpp"
#include "xyo_mir/json.hpp"
#include "xyo_mir/zip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace xyo::lint {

using xyo::mir::JsonArray;
using xyo::mir::JsonObject;
using xyo::mir::JsonValue;

namespace {

bool startsWith(const std::string& s, const char* prefix) {
    size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string jsonScalarToString(const JsonValue& v) {
    if (v.isString()) return v.asString();
    if (v.isNumber()) {
        double d = v.asNumber();
        if (std::isfinite(d) && d == std::floor(d) && std::abs(d) < 1e15) {
            return std::to_string(static_cast<long long>(d));
        }
        std::ostringstream oss;
        oss << d;
        return oss.str();
    }
    if (v.isBool()) return v.asBool() ? "true" : "false";
    return "";
}

std::vector<std::string> parseJsonStringArray(const std::string& raw) {
    std::vector<std::string> res;
    if (raw.empty()) return res;
    JsonValue parsed = xyo::mir::jsonParse(raw);
    if (!parsed.isArray()) return res;
    for (const auto& elem : parsed.asArray()) {
        res.push_back(jsonScalarToString(elem));
    }
    return res;
}

Input parseInput(const JsonValue& val) {
    Input in;
    if (!val.isArray() || val.asArray().size() < 2) return in;
    const auto& arr = val.asArray();
    in.shadowType = static_cast<int>(arr[0].asNumber());
    in.hasObscuredShadow = (in.shadowType == 3);

    const auto& second = arr[1];
    if (second.isString()) {
        in.blockId = second.asString();
        in.isLiteral = false;
    } else if (second.isArray() && second.asArray().size() >= 2) {
        const auto& lit = second.asArray();
        in.isLiteral = true;
        in.literalType = static_cast<int>(lit[0].asNumber());
        in.literalValue = jsonScalarToString(lit[1]);
        if (lit.size() >= 3 && lit[2].isString()) {
            in.literalId = lit[2].asString();
        }
    }
    return in;
}

std::string canonicalizeScript(const Target& t, const std::string& startId, int mode) {
    std::string out;
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = t.getBlock(id);
        if (!b || b->shadow) return;
        out += b->opcode;
        out += '(';
        for (const auto& [k, in] : b->inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            out += k;
            out += '=';
            if (!in.blockId.empty()) {
                rec(in.blockId);
            } else if (in.isLiteral) {
                if (mode == 1) {
                    out += in.literalValue;
                } else {
                    out += '#';
                    out += std::to_string(in.literalType);
                }
            }
            out += ',';
        }
        if (mode == 1) {
            for (const auto& [k, f] : b->fields) {
                out += k;
                out += ':';
                out += f.value;
                out += ',';
            }
        }
        auto sub1 = b->inputs.find("SUBSTACK");
        if (sub1 != b->inputs.end() && !sub1->second.blockId.empty()) {
            out += '{';
            rec(sub1->second.blockId);
            out += '}';
        }
        auto sub2 = b->inputs.find("SUBSTACK2");
        if (sub2 != b->inputs.end() && !sub2->second.blockId.empty()) {
            out += '{';
            rec(sub2->second.blockId);
            out += '}';
        }
        out += ");";
        if (!b->next.empty()) rec(b->next);
    };
    rec(startId);
    return out;
}

} // namespace

BlockCategory getBlockCategory(const std::string& opcode) {
    if (startsWith(opcode, "motion_")) return BlockCategory::Motion;
    if (startsWith(opcode, "looks_")) return BlockCategory::Looks;
    if (startsWith(opcode, "sound_")) return BlockCategory::Sound;
    if (startsWith(opcode, "event_")) return BlockCategory::Events;
    if (startsWith(opcode, "control_")) return BlockCategory::Control;
    if (startsWith(opcode, "sensing_")) return BlockCategory::Sensing;
    if (startsWith(opcode, "operator_")) return BlockCategory::Operators;
    if (startsWith(opcode, "data_")) {
        if (opcode.find("list") != std::string::npos || opcode.find("List") != std::string::npos ||
            opcode == "data_addtolist" || opcode == "data_deleteoflist" ||
            opcode == "data_deletealloflist" || opcode == "data_insertatlist" ||
            opcode == "data_replaceitemoflist" || opcode == "data_itemoflist" ||
            opcode == "data_itemnumoflist" || opcode == "data_lengthoflist" ||
            opcode == "data_listcontainsitem" || opcode == "data_showlist" ||
            opcode == "data_hidelist" || opcode == "data_listcontents") {
            return BlockCategory::List;
        }
        return BlockCategory::Variables;
    }
    if (startsWith(opcode, "procedures_") || startsWith(opcode, "argument_")) return BlockCategory::MyBlocks;
    if (startsWith(opcode, "pen_")) return BlockCategory::Pen;
    if (startsWith(opcode, "music_")) return BlockCategory::Music;
    if (startsWith(opcode, "text2speech_")) return BlockCategory::TextToSpeech;
    if (startsWith(opcode, "translate_")) return BlockCategory::Translate;
    return BlockCategory::Other;
}

bool isHatBlock(const std::string& opcode) {
    return isEventHat(opcode) ||
           opcode == "control_start_as_clone" ||
           opcode == "procedures_definition";
}

bool isEventHat(const std::string& opcode) {
    return opcode == "event_whenflagclicked" ||
           opcode == "event_whenkeypressed" ||
           opcode == "event_whenthisspriteclicked" ||
           opcode == "event_whenstageclicked" ||
           opcode == "event_whenbackdropswitchesto" ||
           opcode == "event_whengreaterthan" ||
           opcode == "event_whenbroadcastreceived" ||
           opcode == "videoSensing_whenMotionGreaterThan";
}

bool isLoopBlock(const std::string& opcode) {
    return opcode == "control_forever" ||
           opcode == "control_repeat" ||
           opcode == "control_repeat_until" ||
           opcode == "control_while" ||
           opcode == "control_for_each";
}

bool isControlBlock(const std::string& opcode) {
    return startsWith(opcode, "control_");
}

bool isTerminatingBlock(const std::string& opcode) {
    return opcode == "control_stop" || opcode == "control_delete_this_clone";
}

bool isBooleanBlock(const std::string& opcode) {
    return opcode == "operator_gt" || opcode == "operator_lt" || opcode == "operator_equals" ||
           opcode == "operator_and" || opcode == "operator_or" || opcode == "operator_not" ||
           opcode == "operator_contains" ||
           opcode == "sensing_touchingobject" || opcode == "sensing_touchingcolor" ||
           opcode == "sensing_coloristouchingcolor" || opcode == "sensing_keypressed" ||
           opcode == "sensing_mousedown" ||
           opcode == "data_listcontainsitem" ||
           opcode == "argument_reporter_boolean";
}

bool isReporterBlock(const std::string& opcode) {
    if (isBooleanBlock(opcode)) return true;
    return startsWith(opcode, "operator_") ||
           opcode == "motion_xposition" || opcode == "motion_yposition" || opcode == "motion_direction" ||
           opcode == "looks_costumenumbername" || opcode == "looks_backdropnumbername" || opcode == "looks_size" ||
           opcode == "sound_volume" ||
           opcode == "sensing_distanceto" || opcode == "sensing_answer" ||
           opcode == "sensing_mousex" || opcode == "sensing_mousey" ||
           opcode == "sensing_loudness" || opcode == "sensing_timer" ||
           opcode == "sensing_of" || opcode == "sensing_current" ||
           opcode == "sensing_dayssince2000" || opcode == "sensing_username" ||
           opcode == "data_variable" || opcode == "data_listcontents" ||
           opcode == "data_itemoflist" || opcode == "data_itemnumoflist" || opcode == "data_lengthoflist" ||
           opcode == "argument_reporter_string_number" ||
           opcode == "music_getTempo" || opcode == "translate_getTranslate" || opcode == "translate_getViewerLanguage";
}

bool isShadowOpcode(const std::string& opcode) {
    return opcode.find("_menu") != std::string::npos ||
           opcode == "procedures_prototype" ||
           opcode == "note" ||
           opcode == "math_number" ||
           opcode == "text" ||
           opcode == "colour_picker";
}

const Input* getInput(const Block& block, const std::string& inputName) {
    auto it = block.inputs.find(inputName);
    return it == block.inputs.end() ? nullptr : &it->second;
}

const Block* getInputBlock(const Target& target, const Block& block, const std::string& inputName) {
    const Input* in = getInput(block, inputName);
    if (!in || in->blockId.empty()) return nullptr;
    return target.getBlock(in->blockId);
}

std::string getFieldValue(const Block& block, const std::string& fieldName) {
    auto it = block.fields.find(fieldName);
    return it == block.fields.end() ? std::string() : it->second.value;
}

std::string getFieldId(const Block& block, const std::string& fieldName) {
    auto it = block.fields.find(fieldName);
    return it == block.fields.end() ? std::string() : it->second.id;
}

std::optional<double> evalStaticNumber(const Target& target, const Input& input) {
    if (input.isLiteral) {
        if (input.literalValue.empty()) return std::nullopt;
        char* end = nullptr;
        double v = std::strtod(input.literalValue.c_str(), &end);
        if (end && *end == '\0' && std::isfinite(v)) return v;
        return std::nullopt;
    }
    if (!input.blockId.empty()) {
        const Block* b = target.getBlock(input.blockId);
        if (b) return evalStaticNumberBlock(target, *b);
    }
    return std::nullopt;
}

std::optional<double> evalStaticNumberBlock(const Target& target, const Block& block) {
    if (block.opcode == "operator_add" || block.opcode == "operator_subtract" ||
        block.opcode == "operator_multiply" || block.opcode == "operator_divide" ||
        block.opcode == "operator_mod") {
        const Input* a = getInput(block, "NUM1");
        const Input* b = getInput(block, "NUM2");
        if (!a || !b) return std::nullopt;
        auto va = evalStaticNumber(target, *a);
        auto vb = evalStaticNumber(target, *b);
        if (!va || !vb) return std::nullopt;
        if (block.opcode == "operator_add") return *va + *vb;
        if (block.opcode == "operator_subtract") return *va - *vb;
        if (block.opcode == "operator_multiply") return *va * *vb;
        if (block.opcode == "operator_divide") return (*vb == 0.0) ? std::nullopt : std::optional<double>(*va / *vb);
        if (block.opcode == "operator_mod") return (*vb == 0.0) ? std::nullopt : std::optional<double>(std::fmod(*va, *vb));
    }
    if (block.opcode == "operator_round") {
        const Input* a = getInput(block, "NUM");
        if (!a) return std::nullopt;
        auto va = evalStaticNumber(target, *a);
        if (va) return std::round(*va);
    }
    return std::nullopt;
}

std::optional<std::string> evalStaticString(const Target& target, const Input& input) {
    if (input.isLiteral) return input.literalValue;
    if (!input.blockId.empty()) {
        const Block* b = target.getBlock(input.blockId);
        if (!b) return std::nullopt;
        if (b->opcode == "operator_join") {
            const Input* s1 = getInput(*b, "STRING1");
            const Input* s2 = getInput(*b, "STRING2");
            if (!s1 || !s2) return std::nullopt;
            auto v1 = evalStaticString(target, *s1);
            auto v2 = evalStaticString(target, *s2);
            if (v1 && v2) return *v1 + *v2;
        }
    }
    return std::nullopt;
}

std::optional<bool> evalStaticBool(const Target& target, const Block& block) {
    if (block.opcode == "operator_not") {
        const Block* op = getInputBlock(target, block, "OPERAND");
        if (!op) return true; // empty not() is true in Scratch
        auto v = evalStaticBool(target, *op);
        if (v) return !*v;
        return std::nullopt;
    }
    if (block.opcode == "operator_and" || block.opcode == "operator_or") {
        const Block* op1 = getInputBlock(target, block, "OPERAND1");
        const Block* op2 = getInputBlock(target, block, "OPERAND2");
        auto v1 = op1 ? evalStaticBool(target, *op1) : std::optional<bool>(false);
        auto v2 = op2 ? evalStaticBool(target, *op2) : std::optional<bool>(false);
        if (v1 && v2) {
            return (block.opcode == "operator_and") ? (*v1 && *v2) : (*v1 || *v2);
        }
        return std::nullopt;
    }
    if (block.opcode == "operator_equals" || block.opcode == "operator_lt" || block.opcode == "operator_gt") {
        const Input* i1 = getInput(block, "OPERAND1");
        const Input* i2 = getInput(block, "OPERAND2");
        if (!i1 || !i2) return std::nullopt;
        auto n1 = evalStaticNumber(target, *i1);
        auto n2 = evalStaticNumber(target, *i2);
        if (n1 && n2) {
            if (block.opcode == "operator_equals") return *n1 == *n2;
            if (block.opcode == "operator_lt") return *n1 < *n2;
            if (block.opcode == "operator_gt") return *n1 > *n2;
        }
        auto s1 = evalStaticString(target, *i1);
        auto s2 = evalStaticString(target, *i2);
        if (s1 && s2) {
            std::string l1 = *s1, l2 = *s2;
            std::transform(l1.begin(), l1.end(), l1.begin(), ::tolower);
            std::transform(l2.begin(), l2.end(), l2.begin(), ::tolower);
            if (block.opcode == "operator_equals") return l1 == l2;
            if (block.opcode == "operator_lt") return l1 < l2;
            if (block.opcode == "operator_gt") return l1 > l2;
        }
    }
    return std::nullopt;
}

void walkScript(const Target& target, const std::string& startBlockId,
                const std::function<void(const Block&)>& fn) {
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;
        fn(*b);
        for (const auto& [k, in] : b->inputs) {
            if (!in.blockId.empty()) rec(in.blockId);
        }
        if (!b->next.empty()) rec(b->next);
    };
    rec(startBlockId);
}

void walkStatements(const Target& target, const std::string& startBlockId,
                    const std::function<void(const Block&)>& fn) {
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;
        fn(*b);
        auto s1 = b->inputs.find("SUBSTACK");
        if (s1 != b->inputs.end() && !s1->second.blockId.empty()) rec(s1->second.blockId);
        auto s2 = b->inputs.find("SUBSTACK2");
        if (s2 != b->inputs.end() && !s2->second.blockId.empty()) rec(s2->second.blockId);
        if (!b->next.empty()) rec(b->next);
    };
    rec(startBlockId);
}

void walkExpressions(const Target& target, const std::string& blockId,
                     const std::function<void(const Block&)>& fn) {
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;
        fn(*b);
        for (const auto& [k, in] : b->inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            if (!in.blockId.empty()) rec(in.blockId);
        }
    };
    rec(blockId);
}

int countScriptStatements(const Target& target, const std::string& startBlockId) {
    int count = 0;
    walkStatements(target, startBlockId, [&](const Block& b) {
        if (!isHatBlock(b.opcode) && !b.shadow) {
            count++;
        }
    });
    return count;
}

bool scriptsEqual(const Target& a, const std::string& startA,
                  const Target& b, const std::string& startB, int mode) {
    std::string ca = canonicalizeScript(a, startA, mode == 3 ? 2 : mode);
    std::string cb = canonicalizeScript(b, startB, mode == 3 ? 2 : mode);
    if (ca.empty() || cb.empty()) return false;
    if (mode != 3) return ca == cb;
    if (ca == cb) return true;
    // Type-3: allow small edit difference (similarity >= 0.85)
    size_t maxLen = std::max(ca.size(), cb.size());
    size_t minLen = std::min(ca.size(), cb.size());
    if (maxLen == 0 || static_cast<double>(minLen) / static_cast<double>(maxLen) < 0.8) return false;
    size_t prefix = 0;
    while (prefix < minLen && ca[prefix] == cb[prefix]) prefix++;
    size_t suffix = 0;
    while (suffix < (minLen - prefix) && ca[ca.size() - 1 - suffix] == cb[cb.size() - 1 - suffix]) suffix++;
    double sim = static_cast<double>(prefix + suffix) / static_cast<double>(maxLen);
    return sim >= 0.85;
}

bool parseProjectJson(const std::string& jsonStr, Program& out, std::string* errOut) {
    JsonValue root = xyo::mir::jsonParse(jsonStr);
    if (!root.isObject()) {
        if (errOut) *errOut = "Failed to parse project.json";
        return false;
    }

    out = Program{};
    const auto& meta = root.get("meta");
    if (meta.isObject()) {
        out.semver = meta.get("semver").asString();
    }
    const auto& exts = root.get("extensions");
    if (exts.isArray()) {
        for (const auto& e : exts.asArray()) {
            if (e.isString()) out.extensions.push_back(e.asString());
        }
    }

    const auto& targets = root.get("targets");
    if (!targets.isArray()) {
        if (errOut) *errOut = "project.json missing targets array";
        return false;
    }

    for (const auto& tv : targets.asArray()) {
        if (!tv.isObject()) continue;
        Target t;
        t.name = tv.get("name").asString();
        t.isStage = tv.get("isStage").asBool();
        if (tv.get("visible").isBool()) t.visible = tv.get("visible").asBool();
        if (tv.get("x").isNumber()) t.x = tv.get("x").asNumber();
        if (tv.get("y").isNumber()) t.y = tv.get("y").asNumber();
        if (tv.get("size").isNumber()) t.size = tv.get("size").asNumber();
        if (tv.get("direction").isNumber()) t.direction = tv.get("direction").asNumber();
        if (tv.get("draggable").isBool()) t.draggable = tv.get("draggable").asBool();
        if (tv.get("rotationStyle").isString()) t.rotationStyle = tv.get("rotationStyle").asString();
        if (tv.get("currentCostume").isNumber()) t.currentCostume = static_cast<int>(tv.get("currentCostume").asNumber());
        if (tv.get("volume").isNumber()) t.volume = tv.get("volume").asNumber();
        if (tv.get("layerOrder").isNumber()) t.layerOrder = static_cast<int>(tv.get("layerOrder").asNumber());

        // Variables
        const auto& vars = tv.get("variables");
        if (vars.isObject()) {
            for (const auto& [vid, vv] : vars.asObject()) {
                if (!vv.isArray() || vv.asArray().size() < 2) continue;
                Variable var;
                var.id = vid;
                var.name = vv.asArray()[0].asString();
                var.initialValue = jsonScalarToString(vv.asArray()[1]);
                if (vv.asArray().size() >= 3 && vv.asArray()[2].isBool()) {
                    var.isCloud = vv.asArray()[2].asBool();
                }
                t.variables[vid] = std::move(var);
            }
        }

        // Lists
        const auto& lists = tv.get("lists");
        if (lists.isObject()) {
            for (const auto& [lid, lv] : lists.asObject()) {
                if (!lv.isArray() || lv.asArray().size() < 2) continue;
                ScratchList lst;
                lst.id = lid;
                lst.name = lv.asArray()[0].asString();
                if (lv.asArray()[1].isArray()) {
                    for (const auto& item : lv.asArray()[1].asArray()) {
                        lst.initialItems.push_back(jsonScalarToString(item));
                    }
                }
                t.lists[lid] = std::move(lst);
            }
        }

        // Broadcasts
        const auto& bcasts = tv.get("broadcasts");
        if (bcasts.isObject()) {
            for (const auto& [bid, bv] : bcasts.asObject()) {
                if (bv.isString()) t.broadcasts[bid] = bv.asString();
            }
        }

        // Costumes
        const auto& costumes = tv.get("costumes");
        if (costumes.isArray()) {
            for (const auto& cv : costumes.asArray()) {
                if (!cv.isObject()) continue;
                Costume c;
                c.name = cv.get("name").asString();
                c.assetId = cv.get("assetId").asString();
                c.dataFormat = cv.get("dataFormat").asString();
                t.costumes.push_back(std::move(c));
            }
        }

        // Sounds
        const auto& sounds = tv.get("sounds");
        if (sounds.isArray()) {
            for (const auto& sv : sounds.asArray()) {
                if (!sv.isObject()) continue;
                Sound s;
                s.name = sv.get("name").asString();
                s.assetId = sv.get("assetId").asString();
                s.dataFormat = sv.get("dataFormat").asString();
                t.sounds.push_back(std::move(s));
            }
        }

        // Blocks
        const auto& blocks = tv.get("blocks");
        if (blocks.isObject()) {
            for (const auto& [bid, bv] : blocks.asObject()) {
                if (!bv.isObject()) continue;
                Block b;
                b.id = bid;
                b.opcode = bv.get("opcode").asString();
                b.next = bv.get("next").asString();
                b.parent = bv.get("parent").asString();
                b.topLevel = bv.get("topLevel").asBool();
                b.shadow = bv.get("shadow").asBool();
                if (bv.get("x").isNumber()) b.x = bv.get("x").asNumber();
                if (bv.get("y").isNumber()) b.y = bv.get("y").asNumber();

                const auto& inputs = bv.get("inputs");
                if (inputs.isObject()) {
                    for (const auto& [iname, iv] : inputs.asObject()) {
                        b.inputs[iname] = parseInput(iv);
                    }
                }

                const auto& fields = bv.get("fields");
                if (fields.isObject()) {
                    for (const auto& [fname, fv] : fields.asObject()) {
                        if (!fv.isArray() || fv.asArray().empty()) continue;
                        Field f;
                        f.value = jsonScalarToString(fv.asArray()[0]);
                        if (fv.asArray().size() >= 2 && fv.asArray()[1].isString()) {
                            f.id = fv.asArray()[1].asString();
                        }
                        b.fields[fname] = std::move(f);
                    }
                }

                const auto& mut = bv.get("mutation");
                if (mut.isObject()) {
                    b.hasMutation = true;
                    b.mutation.proccode = mut.get("proccode").asString();
                    b.mutation.argumentIds = parseJsonStringArray(mut.get("argumentids").asString());
                    b.mutation.argumentNames = parseJsonStringArray(mut.get("argumentnames").asString());
                    b.mutation.argumentDefaults = parseJsonStringArray(mut.get("argumentdefaults").asString());
                    const auto& w = mut.get("warp");
                    if (w.isBool()) b.mutation.warp = w.asBool();
                    else if (w.isString()) b.mutation.warp = (w.asString() == "true");
                    const auto& hn = mut.get("hasnext");
                    if (hn.isBool()) b.mutation.hasNext = hn.asBool();
                    else if (hn.isString()) b.mutation.hasNext = (hn.asString() == "true");
                }

                if (b.topLevel) {
                    t.scripts.push_back(bid);
                }
                t.blockOrder.push_back(bid);
                t.blocks[bid] = std::move(b);
            }
        }

        // Extract ProcedureInfo
        for (const auto& sid : t.scripts) {
            const Block* def = t.getBlock(sid);
            if (!def || def->opcode != "procedures_definition") continue;
            ProcedureInfo pi;
            pi.defBlockId = sid;
            pi.bodyFirstBlockId = def->next;
            const Block* proto = getInputBlock(t, *def, "custom_block");
            if (proto) {
                pi.protoBlockId = proto->id;
                pi.proccode = proto->mutation.proccode;
                pi.argIds = proto->mutation.argumentIds;
                pi.argNames = proto->mutation.argumentNames;
                pi.argDefaults = proto->mutation.argumentDefaults;
                pi.warp = proto->mutation.warp;
            }
            t.procedures.push_back(std::move(pi));
        }

        out.targets.push_back(std::move(t));
    }

    return true;
}

bool loadProgramFromSb3Bytes(const uint8_t* data, size_t size, Program& out, std::string* errOut) {
    xyo::mir::ZipReader zip;
    if (!xyo::mir::ZipReader::open(data, size, zip)) {
        if (errOut) *errOut = "Failed to open SB3 zip archive";
        return false;
    }
    const auto* entry = zip.find("project.json");
    if (!entry) {
        if (errOut) *errOut = "SB3 archive does not contain project.json";
        return false;
    }
    std::vector<uint8_t> raw;
    if (!zip.extract(*entry, raw)) {
        if (errOut) *errOut = "Failed to extract project.json from SB3";
        return false;
    }
    std::string jsonStr(reinterpret_cast<const char*>(raw.data()), raw.size());
    return parseProjectJson(jsonStr, out, errOut);
}

bool loadProgramFromFile(const std::string& path, Program& out, std::string* errOut) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        if (errOut) *errOut = "Failed to open file: " + path;
        return false;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        if (errOut) *errOut = "Empty file: " + path;
        return false;
    }
    bool ok = false;
    // ZIP magic: PK\x03\x04
    if (bytes.size() >= 4 && bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4) {
        ok = loadProgramFromSb3Bytes(bytes.data(), bytes.size(), out, errOut);
    } else {
        std::string jsonStr(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        ok = parseProjectJson(jsonStr, out, errOut);
    }
    if (ok) {
        auto pos = path.find_last_of("/\\");
        out.name = (pos == std::string::npos) ? path : path.substr(pos + 1);
    }
    return ok;
}

} // namespace xyo::lint
