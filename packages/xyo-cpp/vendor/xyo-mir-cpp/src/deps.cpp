// xyo-mir: スクリプト間メモリ依存解析（Rust `src/analysis/deps.rs` の移植）。
#include "xyo_mir/deps.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace xyo::mir::analysis {

const char* targetFieldName(TargetField field) {
    switch (field) {
        case TargetField::X: return "x";
        case TargetField::Y: return "y";
        case TargetField::Dir: return "dir";
        case TargetField::Size: return "size";
        case TargetField::Visible: return "visible";
        case TargetField::RotStyle: return "rot_style";
        case TargetField::Costume: return "costume";
        case TargetField::Effect: return "effect";
        case TargetField::Layer: return "layer";
        case TargetField::Bubble: return "bubble";
        case TargetField::Drag: return "drag";
        case TargetField::Volume: return "volume";
        case TargetField::Sfx: return "sfx";
    }
    return "x";
}

std::optional<TargetField> targetFieldFromName(std::string_view name) {
    if (name == "x") return TargetField::X;
    if (name == "y") return TargetField::Y;
    if (name == "dir") return TargetField::Dir;
    if (name == "size") return TargetField::Size;
    if (name == "visible") return TargetField::Visible;
    if (name == "rot_style") return TargetField::RotStyle;
    if (name == "costume") return TargetField::Costume;
    if (name == "effect") return TargetField::Effect;
    if (name == "layer") return TargetField::Layer;
    if (name == "bubble") return TargetField::Bubble;
    if (name == "drag") return TargetField::Drag;
    if (name == "volume") return TargetField::Volume;
    if (name == "sfx") return TargetField::Sfx;
    return std::nullopt;
}

const char* globalKeyName(GlobalKey key) {
    switch (key) {
        case GlobalKey::Io: return "io";
        case GlobalKey::Timer: return "timer";
        case GlobalKey::Monitor: return "monitor";
        case GlobalKey::Say: return "say";
        case GlobalKey::Audio: return "audio";
        case GlobalKey::Counter: return "counter";
        case GlobalKey::Backdrop: return "backdrop";
        case GlobalKey::Pen: return "pen";
    }
    return "io";
}

std::optional<GlobalKey> globalKeyFromName(std::string_view name) {
    if (name == "io") return GlobalKey::Io;
    if (name == "timer") return GlobalKey::Timer;
    if (name == "monitor") return GlobalKey::Monitor;
    if (name == "say") return GlobalKey::Say;
    if (name == "audio") return GlobalKey::Audio;
    if (name == "counter") return GlobalKey::Counter;
    if (name == "backdrop") return GlobalKey::Backdrop;
    if (name == "pen") return GlobalKey::Pen;
    return std::nullopt;
}

const char* memKeyKindName(MemKey::Kind kind) {
    switch (kind) {
        case MemKey::Kind::Var: return "var";
        case MemKey::Kind::List: return "list";
        case MemKey::Kind::Field: return "field";
        case MemKey::Kind::Global: return "global";
    }
    return "var";
}

const char* accessNoteKindName(AccessNoteKind kind) {
    switch (kind) {
        case AccessNoteKind::Unknown: return "unknown";
        case AccessNoteKind::Spawn: return "spawn";
        case AccessNoteKind::MainThread: return "main_thread";
        case AccessNoteKind::VarDynamic: return "var_dynamic";
    }
    return "unknown";
}

std::optional<AccessNoteKind> accessNoteKindFromName(std::string_view name) {
    if (name == "unknown") return AccessNoteKind::Unknown;
    if (name == "spawn") return AccessNoteKind::Spawn;
    if (name == "main_thread") return AccessNoteKind::MainThread;
    if (name == "var_dynamic") return AccessNoteKind::VarDynamic;
    return std::nullopt;
}

const char* spawnKindName(SpawnKind::Kind kind) {
    switch (kind) {
        case SpawnKind::Kind::Broadcast: return "broadcast";
        case SpawnKind::Kind::BackdropSwitch: return "backdrop_switch";
        case SpawnKind::Kind::Clone: return "clone";
    }
    return "clone";
}

std::optional<SpawnKind::Kind> spawnKindFromName(std::string_view name) {
    if (name == "broadcast") return SpawnKind::Kind::Broadcast;
    if (name == "backdrop_switch") return SpawnKind::Kind::BackdropSwitch;
    if (name == "clone") return SpawnKind::Kind::Clone;
    return std::nullopt;
}

bool ScriptSummary::conflictsMemory(const ScriptSummary& other) const {
    for (const MemKey& w : writes) {
        if (other.writes.count(w) != 0 || other.reads.count(w) != 0) return true;
    }
    for (const MemKey& r : reads) {
        if (other.writes.count(r) != 0) return true;
    }
    return false;
}

void ScriptSummary::pushNote(AccessNoteKind noteKind, std::string op, std::string detail) {
    if (notes.size() >= 8) return;
    for (const AccessNote& n : notes) {
        if (n.kind == noteKind && n.op == op) return;
    }
    notes.push_back(AccessNote{noteKind, std::move(op), std::move(detail)});
}

std::string DependencyGraph::toDot() const {
    std::string out = "graph dependencies {\n";
    for (size_t i = 0; i < scripts.size(); ++i) {
        const ScriptSummary& s = scripts[i];
        const char* tag = s.workerSafe() ? "worker" : (s.safe() ? "main" : "serial");
        out += "  " + std::to_string(i) + " [label=\"t" + std::to_string(s.targetId) +
               ":s" + std::to_string(s.scriptId) + " (" + tag + ")\"];\n";
    }
    for (const ConflictEdge& e : conflicts) {
        out += "  " + std::to_string(e.a) + " -- " + std::to_string(e.b) + ";\n";
    }
    for (const SpawnEdge& edge : spawn_edges) {
        std::string lbl;
        switch (edge.kind.kind) {
            case SpawnKind::Kind::Broadcast: lbl = "broadcast:" + edge.kind.value; break;
            case SpawnKind::Kind::BackdropSwitch: lbl = "backdrop:" + edge.kind.value; break;
            case SpawnKind::Kind::Clone: lbl = "clone"; break;
        }
        out += "  " + std::to_string(edge.fromScript) + " -- " + std::to_string(edge.toScript) +
               " [style=dashed, label=\"" + lbl + "\"];\n";
    }
    out += "}\n";
    return out;
}

// ---------------- JSON 変換（Rust serde 形式） ----------------

namespace {

JsonValue hatToJson(const HatKind& hat) {
    JsonObject o;
    o["kind"] = JsonValue(std::string(hatKindName(hat.kind)));
    if (hat.hasValue()) o["value"] = JsonValue(hat.value);
    return JsonValue(std::move(o));
}

JsonValue memKeyToJsonImpl(const MemKey& key) {
    JsonObject o;
    o["kind"] = JsonValue(std::string(memKeyKindName(key.kind)));
    switch (key.kind) {
        case MemKey::Kind::Var:
            o["target_id"] = JsonValue(static_cast<double>(key.targetId));
            o["var_id"] = JsonValue(static_cast<double>(key.varId));
            break;
        case MemKey::Kind::List:
            o["target_id"] = JsonValue(static_cast<double>(key.targetId));
            o["list_id"] = JsonValue(static_cast<double>(key.listId));
            break;
        case MemKey::Kind::Field:
            o["target_id"] = JsonValue(static_cast<double>(key.targetId));
            o["field"] = JsonValue(std::string(targetFieldName(key.field)));
            break;
        case MemKey::Kind::Global:
            o["key"] = JsonValue(std::string(globalKeyName(key.key)));
            break;
    }
    return JsonValue(std::move(o));
}

JsonValue memKeySetToJson(const std::set<MemKey>& keys) {
    JsonArray arr;
    arr.reserve(keys.size());
    for (const MemKey& k : keys) arr.push_back(memKeyToJsonImpl(k));
    return JsonValue(std::move(arr));
}

JsonValue spawnEdgeToJson(const SpawnEdge& edge) {
    JsonObject o;
    o["from_script"] = JsonValue(static_cast<double>(edge.fromScript));
    o["to_script"] = JsonValue(static_cast<double>(edge.toScript));
    o["kind"] = spawnKindToJson(edge.kind);
    return JsonValue(std::move(o));
}

} // namespace

JsonValue memKeyToJson(const MemKey& key) { return memKeyToJsonImpl(key); }

JsonValue spawnKindToJson(const SpawnKind& kind) {
    JsonObject o;
    o["kind"] = JsonValue(std::string(spawnKindName(kind.kind)));
    if (kind.kind == SpawnKind::Kind::Broadcast || kind.kind == SpawnKind::Kind::BackdropSwitch) {
        o["value"] = JsonValue(kind.value);
    }
    return JsonValue(std::move(o));
}

JsonValue dependencyGraphToJson(const DependencyGraph& graph) {
    JsonObject root;

    JsonArray scripts;
    scripts.reserve(graph.scripts.size());
    for (const ScriptSummary& s : graph.scripts) {
        JsonObject o;
        o["target_id"] = JsonValue(static_cast<double>(s.targetId));
        o["script_id"] = JsonValue(static_cast<double>(s.scriptId));
        o["hat"] = hatToJson(s.hat);
        o["reads"] = memKeySetToJson(s.reads);
        o["writes"] = memKeySetToJson(s.writes);
        o["spawns_or_stops"] = JsonValue(s.spawnsOrStops);
        o["has_unknown"] = JsonValue(s.hasUnknown);
        o["var_dynamic"] = JsonValue(s.varDynamic);
        o["main_thread"] = JsonValue(s.mainThread);
        if (!s.notes.empty()) {
            JsonArray notes;
            notes.reserve(s.notes.size());
            for (const AccessNote& n : s.notes) {
                JsonObject no;
                no["kind"] = JsonValue(std::string(accessNoteKindName(n.kind)));
                no["op"] = JsonValue(n.op);
                no["detail"] = JsonValue(n.detail);
                notes.push_back(JsonValue(std::move(no)));
            }
            o["notes"] = JsonValue(std::move(notes));
        }
        scripts.push_back(JsonValue(std::move(o)));
    }
    root["scripts"] = JsonValue(std::move(scripts));

    JsonArray conflicts;
    conflicts.reserve(graph.conflicts.size());
    for (const ConflictEdge& e : graph.conflicts) {
        JsonArray pair;
        pair.push_back(JsonValue(static_cast<double>(e.a)));
        pair.push_back(JsonValue(static_cast<double>(e.b)));
        conflicts.push_back(JsonValue(std::move(pair)));
    }
    root["conflicts"] = JsonValue(std::move(conflicts));

    JsonArray groups;
    groups.reserve(graph.parallel_groups.size());
    for (const std::vector<size_t>& g : graph.parallel_groups) {
        JsonArray ga;
        ga.reserve(g.size());
        for (size_t v : g) ga.push_back(JsonValue(static_cast<double>(v)));
        groups.push_back(JsonValue(std::move(ga)));
    }
    root["parallel_groups"] = JsonValue(std::move(groups));

    if (!graph.spawn_edges.empty()) {
        JsonArray edges;
        edges.reserve(graph.spawn_edges.size());
        for (const SpawnEdge& e : graph.spawn_edges) edges.push_back(spawnEdgeToJson(e));
        root["spawn_edges"] = JsonValue(std::move(edges));
    }

    return JsonValue(std::move(root));
}

// ---------------- 解析本体 ----------------

namespace {

struct SpawnIntent {
    std::set<std::string> broadcasts;
    std::set<std::string> backdrops;
    bool clonesTarget = false;
};

MemKey varKey(const Target& target, VarId varId) {
    uint32_t tid = target.id;
    for (const VarDecl& v : target.variables) {
        if (v.id == varId) {
            tid = (v.scope == VariableScope::Global) ? 0 : target.id;
            break;
        }
    }
    return MemKey::var(tid, varId);
}

MemKey listKey(const Target& target, ListId listId) {
    uint32_t tid = target.id;
    for (const ListDecl& l : target.lists) {
        if (l.id == listId) {
            tid = (l.scope == VariableScope::Global) ? 0 : target.id;
            break;
        }
    }
    return MemKey::list(tid, listId);
}

void recordHostOp(uint32_t tid, HostOp op, const std::vector<ValueId>& args,
                  ScriptSummary& summary, SpawnIntent& intent,
                  const std::unordered_map<ValueId, std::string>& constStrings) {
    auto rf = [&summary, tid](TargetField field) {
        summary.reads.insert(MemKey::makeField(tid, field));
    };
    auto wf = [&summary, tid, op](TargetField field) {
        summary.writes.insert(MemKey::makeField(tid, field));
        summary.mainThread = true;
        summary.pushNote(AccessNoteKind::MainThread, hostOpName(op),
                         "mutates target visual/renderer field");
    };
    auto rg = [&summary](GlobalKey key) { summary.reads.insert(MemKey::global(key)); };
    auto wg = [&summary](GlobalKey key) { summary.writes.insert(MemKey::global(key)); };

    switch (op) {
        // Motion
        case HostOp::MotionMoveSteps:
            rf(TargetField::Dir);
            wf(TargetField::X);
            wf(TargetField::Y);
            break;
        case HostOp::MotionTurnRight:
        case HostOp::MotionTurnLeft:
        case HostOp::MotionPointInDirection:
            wf(TargetField::Dir);
            break;
        case HostOp::MotionPointTowards:
            rf(TargetField::X);
            rf(TargetField::Y);
            rg(GlobalKey::Io);
            wf(TargetField::Dir);
            break;
        case HostOp::MotionGoto:
        case HostOp::MotionGlideTo:
            rg(GlobalKey::Io);
            wf(TargetField::X);
            wf(TargetField::Y);
            break;
        case HostOp::MotionGotoXY:
        case HostOp::MotionGlideSecsToXY:
            wf(TargetField::X);
            wf(TargetField::Y);
            break;
        case HostOp::MotionChangeXBy:
        case HostOp::MotionSetX:
            wf(TargetField::X);
            break;
        case HostOp::MotionChangeYBy:
        case HostOp::MotionSetY:
            wf(TargetField::Y);
            break;
        case HostOp::MotionIfOnEdgeBounce:
            rf(TargetField::RotStyle);
            wf(TargetField::X);
            wf(TargetField::Y);
            wf(TargetField::Dir);
            break;
        case HostOp::MotionSetRotationStyle:
            wf(TargetField::RotStyle);
            break;
        case HostOp::MotionXPosition:
            rf(TargetField::X);
            break;
        case HostOp::MotionYPosition:
            rf(TargetField::Y);
            break;
        case HostOp::MotionDirection:
            rf(TargetField::Dir);
            break;

        // Looks
        case HostOp::LooksSay:
        case HostOp::LooksSayForSecs:
        case HostOp::LooksThink:
        case HostOp::LooksThinkForSecs:
            wf(TargetField::Bubble);
            wg(GlobalKey::Say);
            break;
        case HostOp::LooksSwitchCostumeTo:
        case HostOp::LooksNextCostume:
            wf(TargetField::Costume);
            break;
        case HostOp::LooksSwitchBackdropTo:
        case HostOp::LooksSwitchBackdropToAndWait: {
            wg(GlobalKey::Backdrop);
            summary.spawnsOrStops = true;
            summary.pushNote(AccessNoteKind::Spawn, hostOpName(op),
                             "switches backdrop and starts backdrop hats");
            if (!args.empty()) {
                auto it = constStrings.find(args[0]);
                if (it != constStrings.end()) intent.backdrops.insert(it->second);
            }
            break;
        }
        case HostOp::LooksNextBackdrop:
            wg(GlobalKey::Backdrop);
            summary.spawnsOrStops = true;
            summary.pushNote(AccessNoteKind::Spawn, hostOpName(op),
                             "advances backdrop and starts backdrop hats");
            break;
        case HostOp::LooksChangeSizeBy:
        case HostOp::LooksSetSizeTo:
            wf(TargetField::Size);
            break;
        case HostOp::LooksChangeEffectBy:
        case HostOp::LooksSetEffectTo:
        case HostOp::LooksClearGraphicEffects:
            wf(TargetField::Effect);
            break;
        case HostOp::LooksShow:
        case HostOp::LooksHide:
            wf(TargetField::Visible);
            break;
        case HostOp::LooksGotoFrontBack:
        case HostOp::LooksGoForwardBackwardLayers:
            wf(TargetField::Layer);
            summary.spawnsOrStops = true;
            summary.pushNote(AccessNoteKind::Spawn, hostOpName(op),
                             "reorders global drawable layers");
            break;
        case HostOp::LooksCostumeNumberName:
            rf(TargetField::Costume);
            break;
        case HostOp::LooksBackdropNumberName:
            rg(GlobalKey::Backdrop);
            break;
        case HostOp::LooksSize:
            rf(TargetField::Size);
            break;

        // Sound
        case HostOp::SoundPlay:
        case HostOp::SoundPlayUntilDone:
        case HostOp::SoundStopAllSounds:
            wg(GlobalKey::Audio);
            summary.mainThread = true;
            summary.pushNote(AccessNoteKind::MainThread, hostOpName(op), "audio engine call");
            break;
        case HostOp::SoundChangeEffectBy:
        case HostOp::SoundSetEffectTo:
        case HostOp::SoundClearEffects:
            wf(TargetField::Sfx);
            break;
        case HostOp::SoundChangeVolumeBy:
        case HostOp::SoundSetVolumeTo:
            wf(TargetField::Volume);
            break;
        case HostOp::SoundVolume:
            rf(TargetField::Volume);
            break;

        // Event
        case HostOp::EventBroadcast:
        case HostOp::EventBroadcastAndWait: {
            summary.spawnsOrStops = true;
            summary.pushNote(AccessNoteKind::Spawn, hostOpName(op), "spawns broadcast hats");
            if (!args.empty()) {
                auto it = constStrings.find(args[0]);
                if (it != constStrings.end()) intent.broadcasts.insert(it->second);
            }
            break;
        }

        // Control
        case HostOp::ControlCreateCloneOf:
            summary.spawnsOrStops = true;
            summary.pushNote(AccessNoteKind::Spawn, hostOpName(op), "spawns clone target");
            intent.clonesTarget = true;
            break;
        case HostOp::ControlGetCounter:
            rg(GlobalKey::Counter);
            break;
        case HostOp::ControlIncrCounter:
        case HostOp::ControlClearCounter:
            wg(GlobalKey::Counter);
            break;

        // Sensing
        case HostOp::SensingTouchingObject:
        case HostOp::SensingTouchingColor:
        case HostOp::SensingColorIsTouchingColor:
            rf(TargetField::X);
            rf(TargetField::Y);
            rg(GlobalKey::Io);
            summary.mainThread = true;
            summary.pushNote(AccessNoteKind::MainThread, hostOpName(op),
                             "renderer hit-test requires main thread");
            break;
        case HostOp::SensingDistanceTo:
            rf(TargetField::X);
            rf(TargetField::Y);
            rg(GlobalKey::Io);
            break;
        case HostOp::SensingAskAndWait:
            wg(GlobalKey::Io);
            summary.mainThread = true;
            summary.pushNote(AccessNoteKind::MainThread, hostOpName(op), "interactive prompt");
            break;
        case HostOp::SensingAnswer:
        case HostOp::SensingKeyPressed:
        case HostOp::SensingMouseDown:
        case HostOp::SensingMouseX:
        case HostOp::SensingMouseY:
        case HostOp::SensingLoudness:
        case HostOp::SensingLoud:
        case HostOp::SensingCurrent:
        case HostOp::SensingDaysSince2000:
        case HostOp::SensingUsername:
            rg(GlobalKey::Io);
            break;
        case HostOp::SensingSetDragMode:
            wf(TargetField::Drag);
            break;
        case HostOp::SensingTimer:
            rg(GlobalKey::Timer);
            break;
        case HostOp::SensingResetTimer:
            wg(GlobalKey::Timer);
            break;
        case HostOp::SensingOf:
            summary.varDynamic = true;
            summary.hasUnknown = true;
            summary.pushNote(AccessNoteKind::VarDynamic, hostOpName(op),
                             "dynamic cross-target property/variable lookup");
            break;

        // Data UI monitors
        case HostOp::DataShowVariable:
        case HostOp::DataHideVariable:
        case HostOp::DataShowList:
        case HostOp::DataHideList:
            wg(GlobalKey::Monitor);
            summary.spawnsOrStops = true;
            summary.pushNote(AccessNoteKind::Spawn, hostOpName(op), "mutates monitor list");
            break;

        // Pen
        case HostOp::PenClear:
        case HostOp::PenStamp:
        case HostOp::PenDown:
        case HostOp::PenUp:
        case HostOp::PenSetColorToColor:
        case HostOp::PenChangeColorParamBy:
        case HostOp::PenSetColorParamTo:
        case HostOp::PenChangeSizeBy:
        case HostOp::PenSetSizeTo:
        case HostOp::PenSetHueLegacy:
        case HostOp::PenChangeHueLegacy:
        case HostOp::PenSetShadeLegacy:
        case HostOp::PenChangeShadeLegacy:
            wg(GlobalKey::Pen);
            summary.mainThread = true;
            summary.pushNote(AccessNoteKind::MainThread, hostOpName(op), "pen canvas mutation");
            break;
    }
}

void walkRegion(const Module& module, const Target& target, const Region& region,
                ScriptSummary& summary, SpawnIntent& intent,
                std::unordered_set<uint32_t>& visitedProcs,
                std::unordered_map<ValueId, std::string>& constStrings) {
    const uint32_t tid = target.id;
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::ConstStr:
                if (!node.results.empty()) {
                    constStrings[node.results[0].id] = module.stringAt(op.strValue);
                }
                break;
            case OpKind::VarGet:
            case OpKind::VarGetF64:
                summary.reads.insert(varKey(target, op.var));
                break;
            case OpKind::VarSet:
            case OpKind::VarSetF64:
                summary.writes.insert(varKey(target, op.var));
                break;
            case OpKind::ListGet:
            case OpKind::ListGetF64:
            case OpKind::ListLen:
            case OpKind::ListIndexOf:
            case OpKind::ListContains:
            case OpKind::ListContents:
                summary.reads.insert(listKey(target, op.list));
                break;
            case OpKind::ListReplace:
            case OpKind::ListReplaceF64:
            case OpKind::ListPush:
            case OpKind::ListInsert:
            case OpKind::ListDelete:
            case OpKind::ListDeleteAll:
                summary.writes.insert(listKey(target, op.list));
                break;
            case OpKind::ListZip:
                summary.reads.insert(listKey(target, op.lhs));
                summary.reads.insert(listKey(target, op.rhs));
                summary.writes.insert(listKey(target, op.dst));
                break;
            case OpKind::ListMapScalar:
                summary.reads.insert(listKey(target, op.src));
                summary.writes.insert(listKey(target, op.dst));
                break;
            case OpKind::ScRandom:
                summary.reads.insert(MemKey::global(GlobalKey::Io));
                break;
            case OpKind::CtrlIf:
                walkRegion(module, target, *op.thenRegion, summary, intent, visitedProcs, constStrings);
                if (op.elseRegion.has_value()) {
                    walkRegion(module, target, *op.elseRegion.value(), summary, intent,
                               visitedProcs, constStrings);
                }
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
                walkRegion(module, target, *op.body, summary, intent, visitedProcs, constStrings);
                break;
            case OpKind::CtrlForEach:
                summary.writes.insert(varKey(target, op.var));
                walkRegion(module, target, *op.body, summary, intent, visitedProcs, constStrings);
                break;
            case OpKind::CtrlWhile:
                walkRegion(module, target, *op.condRegion, summary, intent, visitedProcs, constStrings);
                walkRegion(module, target, *op.bodyRegion, summary, intent, visitedProcs, constStrings);
                break;
            case OpKind::CtrlCall: {
                const Procedure* proc = nullptr;
                for (const Procedure& p : target.procedures) {
                    if (p.id == op.procId) { proc = &p; break; }
                }
                if (proc == nullptr && static_cast<size_t>(op.procId) < target.procedures.size()) {
                    proc = &target.procedures[op.procId];
                }
                if (proc != nullptr) {
                    if (visitedProcs.insert(proc->id).second) {
                        walkRegion(module, target, proc->body, summary, intent, visitedProcs, constStrings);
                    }
                } else {
                    summary.hasUnknown = true;
                    summary.pushNote(AccessNoteKind::Unknown, "ctrl.call",
                                     "unresolved procedure @" + std::to_string(op.procId));
                }
                break;
            }
            case OpKind::CtrlStop:
                summary.spawnsOrStops = true;
                summary.pushNote(AccessNoteKind::Spawn, "ctrl.stop", "stops thread(s)");
                break;
            case OpKind::Host:
                recordHostOp(tid, op.hostOp, op.args, summary, intent, constStrings);
                break;
            case OpKind::ExtCall: {
                const std::string opName = module.stringAt(op.opcode);
                if (node.effects.intersects(EffectMask::SPAWNS_OR_STOPS)) {
                    summary.spawnsOrStops = true;
                    summary.pushNote(AccessNoteKind::Spawn, opName,
                                     "extension op spawns/stops threads");
                }
                if (!node.effects.isPure()) {
                    summary.hasUnknown = true;
                    summary.pushNote(AccessNoteKind::Unknown, opName,
                                     "impure extension op treated conservatively");
                }
                break;
            }
            case OpKind::HostCall:
                summary.hasUnknown = true;
                summary.pushNote(AccessNoteKind::Unknown, module.stringAt(op.nameId),
                                 "untyped host.call");
                break;
            default:
                break;
        }
    }
}

/// Bernstein 交集合（MemKey 順）。
std::vector<MemKey> conflictKeys(const ScriptSummary& a, const ScriptSummary& b) {
    std::set<MemKey> keys;
    for (const MemKey& w : a.writes) {
        if (b.writes.count(w) != 0 || b.reads.count(w) != 0) keys.insert(w);
    }
    for (const MemKey& r : a.reads) {
        if (b.writes.count(r) != 0) keys.insert(r);
    }
    return std::vector<MemKey>(keys.begin(), keys.end());
}

} // namespace

DependencyGraph analyzeDependencies(const Module& module) {
    std::vector<ScriptSummary> scripts;
    std::vector<SpawnIntent> spawnIntents;

    for (const Target& target : module.targets) {
        for (const Script& script : target.scripts) {
            ScriptSummary summary;
            summary.targetId = target.id;
            summary.scriptId = script.id;
            summary.hat = script.hat;
            SpawnIntent intent;
            std::unordered_set<uint32_t> visitedProcs;
            std::unordered_map<ValueId, std::string> constStrings;
            walkRegion(module, target, script.body, summary, intent, visitedProcs, constStrings);
            scripts.push_back(std::move(summary));
            spawnIntents.push_back(std::move(intent));
        }
    }

    const size_t n = scripts.size();
    std::vector<ConflictEdge> conflicts;
    UnionFind uf(n);
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            const bool conflict =
                !scripts[i].safe() || !scripts[j].safe() || scripts[i].conflictsMemory(scripts[j]);
            if (conflict) {
                ConflictEdge edge;
                edge.a = i;
                edge.b = j;
                edge.keys = conflictKeys(scripts[i], scripts[j]);
                conflicts.push_back(std::move(edge));
                uf.unite(i, j);
            }
        }
    }

    std::vector<std::vector<size_t>> parallelGroups = uf.components();

    std::vector<SpawnEdge> spawnEdges;
    for (size_t fromIdx = 0; fromIdx < spawnIntents.size(); ++fromIdx) {
        const SpawnIntent& intent = spawnIntents[fromIdx];
        const uint32_t fromTid = scripts[fromIdx].targetId;
        for (size_t toIdx = 0; toIdx < scripts.size(); ++toIdx) {
            const ScriptSummary& targetScript = scripts[toIdx];
            switch (targetScript.hat.kind) {
                case HatKind::Kind::Broadcast:
                    if (intent.broadcasts.count(targetScript.hat.value) != 0) {
                        spawnEdges.push_back(SpawnEdge{fromIdx, toIdx,
                                                       SpawnKind::broadcast(targetScript.hat.value)});
                    }
                    break;
                case HatKind::Kind::BackdropSwitch:
                    if (intent.backdrops.count(targetScript.hat.value) != 0) {
                        spawnEdges.push_back(SpawnEdge{fromIdx, toIdx,
                                                       SpawnKind::backdropSwitch(targetScript.hat.value)});
                    }
                    break;
                case HatKind::Kind::CloneStart:
                    if (intent.clonesTarget && targetScript.targetId == fromTid) {
                        spawnEdges.push_back(SpawnEdge{fromIdx, toIdx, SpawnKind::clone()});
                    }
                    break;
                default:
                    break;
            }
        }
    }

    DependencyGraph graph;
    graph.scripts = std::move(scripts);
    graph.conflicts = std::move(conflicts);
    graph.parallel_groups = std::move(parallelGroups);
    graph.spawn_edges = std::move(spawnEdges);
    return graph;
}

// ---------------- 汎用グラフ部品 ----------------

std::vector<std::vector<size_t>> UnionFind::components() const {
    std::unordered_map<size_t, std::vector<size_t>> byRoot;
    std::vector<size_t> roots;
    for (size_t i = 0; i < parent.size(); ++i) {
        size_t root = find(i);
        auto it = byRoot.find(root);
        if (it == byRoot.end()) {
            roots.push_back(root);
            byRoot.emplace(root, std::vector<size_t>{i});
        } else {
            it->second.push_back(i);
        }
    }
    std::vector<std::vector<size_t>> groups;
    groups.reserve(byRoot.size());
    for (size_t root : roots) {
        std::vector<size_t>& g = byRoot[root];
        std::sort(g.begin(), g.end());
        groups.push_back(std::move(g));
    }
    std::sort(groups.begin(), groups.end(), [](const std::vector<size_t>& a, const std::vector<size_t>& b) {
        size_t af = a.empty() ? 0 : a[0];
        size_t bf = b.empty() ? 0 : b[0];
        return af < bf;
    });
    return groups;
}

std::vector<std::vector<size_t>> ConflictGraph::groups() const {
    UnionFind uf(n);
    for (size_t i = 0; i < adj.size() && i < n; ++i) {
        for (size_t j : adj[i]) {
            uf.unite(i, j);
        }
    }
    return uf.components();
}

ConflictGraph buildConflictGraph(size_t n, const std::function<bool(size_t, size_t)>& conflictsFn) {
    ConflictGraph graph;
    graph.n = n;
    graph.adj.assign(n, std::vector<size_t>{});
    if (!conflictsFn) return graph;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            if (conflictsFn(i, j)) {
                graph.adj[i].push_back(j);
                graph.adj[j].push_back(i);
            }
        }
    }
    for (std::vector<size_t>& row : graph.adj) {
        std::sort(row.begin(), row.end());
        row.erase(std::unique(row.begin(), row.end()), row.end());
    }
    return graph;
}

std::string conflictGraphToDot(const ConflictGraph& graph, const std::vector<std::string>& names) {
    std::string out = "graph dependencies {\n";
    for (size_t i = 0; i < graph.n; ++i) {
        std::string label = std::to_string(i);
        if (i < names.size() && !names[i].empty()) label = names[i];
        out += "  " + std::to_string(i) + " [label=\"" + label + "\"];\n";
    }
    for (size_t i = 0; i < graph.n && i < graph.adj.size(); ++i) {
        for (size_t j : graph.adj[i]) {
            if (j <= i || j >= graph.n) continue;
            out += "  " + std::to_string(i) + " -- " + std::to_string(j) + ";\n";
        }
    }
    out += "}\n";
    return out;
}

std::string conflictGraphToLabeledDigraphDot(
    const ConflictGraph& graph,
    const std::vector<std::string>& names,
    const std::vector<std::pair<size_t, size_t>>& edges,
    const std::vector<std::string>& edgeLabels,
    std::string_view graphName) {
    auto esc = [](std::string_view s) {
        std::string r;
        r.reserve(s.size());
        for (char c : s) {
            if (c == '"' || c == '\\') r.push_back('\\');
            r.push_back(c);
        }
        return r;
    };
    std::string out = "digraph ";
    out.append(graphName);
    out += " {\n";
    for (size_t i = 0; i < graph.n; ++i) {
        std::string label = (i < names.size() && !names[i].empty())
                                ? names[i]
                                : ("t" + std::to_string(i));
        out += "  n" + std::to_string(i) + " [label=\"" + esc(label) + "\"];\n";
    }
    for (size_t k = 0; k < edges.size(); ++k) {
        auto [a, b] = edges[k];
        out += "  n" + std::to_string(a) + " -> n" + std::to_string(b);
        if (k < edgeLabels.size() && !edgeLabels[k].empty()) {
            out += " [dir=none, label=\"" + esc(edgeLabels[k]) + "\"]";
        } else {
            out += " [dir=none]";
        }
        out += ";\n";
    }
    out += "}\n";
    return out;
}

} // namespace xyo::mir::analysis
