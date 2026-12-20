#include "xyo_lint/ast.hpp"
#include "xyo_lint/metric.hpp"
#include "registry.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xyo::lint {
namespace {

// ---------------------------------------------------------------------------
// Common utilities
// ---------------------------------------------------------------------------

std::string normalizeOpcode(const std::string& opcode) {
    std::string s = opcode;
    auto dot = s.find('.');
    if (dot != std::string::npos) {
        s = s.substr(dot + 1);
        auto strip = [&](const char* prefix) {
            size_t n = std::char_traits<char>::length(prefix);
            if (s.rfind(prefix, 0) == 0) s.erase(0, n);
        };
        strip("meos_");
        strip("codey_");
        strip("mcore_");
        strip("auriga_");
        strip("megapi_");
    }
    return s;
}

const std::unordered_set<std::string>& eventOpcodes() {
    static const std::unordered_set<std::string> s = {
        "event_whenflagclicked", "event_whenstageclicked", "event_whenthisspriteclicked",
        "event_whenbroadcastreceived", "event_whenbackdropswitchesto", "event_whengreaterthan",
        "event_whenkeypressed", "control_start_as_clone",
        "when_board_launch", "main", "when_board_shake", "when_board_tilt", "when_board_button",
        "when_volume_over", "when_brightness_less", "when_button_press",
        "videoSensing_whenMotionGreaterThan",
        "quantum_whenSuperpositionStart", "quantum_whenEntanglementStart", "quantum_whenMeasured"
    };
    return s;
}

const std::unordered_set<std::string>& menuOpcodes() {
    static const std::unordered_set<std::string> s = {
        "motion_goto_menu", "motion_glideto_menu", "motion_pointtowards_menu",
        "looks_costume", "looks_backdrops", "sound_sounds_menu", "control_create_clone_of_menu",
        "sensing_distancetomenu", "sensing_touchingobjectmenu", "sensing_keyoptions",
        "sensing_of_object_menu", "pen_menu_colorParam", "text2speech_menu_voices",
        "text2speech_menu_languages", "music_menu_DRUM", "note", "music_menu_INSTRUMENT",
        "translate_menu_languages", "videoSensing_menu_VIDEO_STATE",
        "videoSensing_menu_ATTRIBUTE", "videoSensing_menu_SUBJECT"
    };
    return s;
}

const std::unordered_set<std::string>& numExprOpcodes() {
    static const std::unordered_set<std::string> s = {
        "operator_add", "operator_subtract", "operator_multiply", "operator_divide",
        "operator_mod", "operator_random", "operator_round", "operator_length",
        "data_lengthoflist", "data_itemnumoflist", "sensing_timer", "sensing_dayssince2000",
        "sensing_current", "sensing_distanceto", "sensing_mousex", "sensing_mousey",
        "sensing_loudness", "operator_mathop", "sound_volume", "motion_xposition",
        "motion_yposition", "motion_direction", "looks_size", "videoSensing_videoOn",
        "detect_sound_volume", "detect_potentiometer", "detect_volume", "detect_lightness",
        "dump_energy", "detect_shaked_strength", "detect_gyro_roll_angle",
        "detect_gyro_pitch_angle", "detect_rotatex_angle", "detect_rotatey_angle",
        "detect_rotatez_angle", "detect_time", "rocky_detect_rgb", "rocky_detect_lightness",
        "rocky_detect_reflection", "rocky_detect_ir_reflection", "rocky_detect_grey",
        "detect_external_light", "detect_external_ultrasonic", "detect_external_linefollower",
        "detect_timer", "music_getTempo"
    };
    return s;
}

const std::unordered_set<std::string>& stringExprOpcodes() {
    static const std::unordered_set<std::string> s = {
        "operator_join", "operator_letter_of", "sensing_username", "data_itemoflist",
        "looks_costumenumbername", "looks_backdropnumbername", "sensing_answer", "sensing_of",
        "comm_receive_ir", "detect_ir", "translate_getViewerLanguage", "translate_getTranslate"
    };
    return s;
}

const std::unordered_set<std::string>& boolExprOpcodes() {
    static const std::unordered_set<std::string> s = {
        "sensing_touchingobject", "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_keypressed", "sensing_mousedown", "operator_gt", "operator_lt",
        "operator_equals", "operator_and", "operator_or", "operator_not", "operator_contains",
        "data_listcontainsitem", "event_led_matrix_position_is_light", "event_button_pressed",
        "event_connect_rocky", "event_is_shaked", "event_is_tilt", "event_is_orientate_to",
        "rocky_event_obstacles_ahead", "event_is_color", "event_external_linefollower",
        "event_board_button_pressed", "event_ir_remote"
    };
    return s;
}

bool isExpressionOpcode(const std::string& opcode) {
    std::string o = normalizeOpcode(opcode);
    return numExprOpcodes().count(o) || stringExprOpcodes().count(o) ||
           boolExprOpcodes().count(o) || o == "argument_reporter_string_number" ||
           o == "argument_reporter_boolean";
}

bool isEventOpcode(const std::string& opcode) {
    return eventOpcodes().count(normalizeOpcode(opcode)) > 0;
}

bool isMenuOpcode(const std::string& opcode) {
    if (opcode.empty()) return false;
    switch (opcode[0]) {
        case 'm':
            return opcode == "motion_goto_menu" || opcode == "motion_glideto_menu" ||
                   opcode == "motion_pointtowards_menu" || opcode == "music_menu_DRUM" ||
                   opcode == "music_menu_INSTRUMENT";
        case 'l':
            return opcode == "looks_costume" || opcode == "looks_backdrops";
        case 's':
            return opcode == "sound_sounds_menu" || opcode == "sensing_distancetomenu" ||
                   opcode == "sensing_touchingobjectmenu" ||
                   opcode == "sensing_keyoptions" || opcode == "sensing_of_object_menu";
        case 'c':
            return opcode == "control_create_clone_of_menu";
        case 'p':
            return opcode == "pen_menu_colorParam";
        case 't':
            return opcode == "text2speech_menu_voices" ||
                   opcode == "text2speech_menu_languages" ||
                   opcode == "translate_menu_languages";
        case 'n':
            return opcode == "note";
        case 'v':
            return opcode == "videoSensing_menu_VIDEO_STATE" ||
                   opcode == "videoSensing_menu_ATTRIBUTE" ||
                   opcode == "videoSensing_menu_SUBJECT";
        default:
            return false;
    }
}

const std::unordered_set<std::string>& knownOpcodes() {
    static const std::unordered_set<std::string> s = [] {
        std::unordered_set<std::string> k;
        auto add = [&](std::initializer_list<const char*> names) {
            for (const char* n : names) k.insert(n);
        };
        add({
            // ActorLookStmtOpcode
            "sensing_askandwait", "looks_nextbackdrop", "looks_switchbackdroptoandwait",
            "looks_switchbackdropto", "looks_cleargraphiceffects", "data_showvariable",
            "data_hidevariable", "data_showlist", "data_hidelist", "looks_changeeffectby",
            "looks_seteffectto",
            // ActorSoundStmtOpcode
            "sound_playuntildone", "sound_play", "sound_cleareffects", "sound_stopallsounds",
            "sound_seteffectto", "sound_setvolumeto", "sound_changevolumeby", "sound_changeeffectby",
            // CallStmtOpcode
            "procedures_call",
            // CommonStmtOpcode
            "control_wait", "control_wait_until", "control_stop", "control_create_clone_of",
            "event_broadcast", "event_broadcastandwait", "sensing_resettimer",
            "data_changevariableby",
            // ControlStmtOpcode
            "control_if", "control_if_else", "control_repeat", "control_repeat_until",
            "control_forever",
            // ListStmtOpcode
            "data_replaceitemoflist", "data_insertatlist", "data_deletealloflist",
            "data_deleteoflist", "data_addtolist",
            // MusicOpcode
            "music_playDrumForBeats", "music_restForBeats", "music_playNoteForBeats",
            "music_setInstrument", "music_setTempo", "music_changeTempo",
            // PenOpcode
            "pen_clear", "pen_stamp", "pen_penDown", "pen_penUp", "pen_setPenColorToColor",
            "pen_setPenColorParamTo", "pen_changePenColorParamBy", "pen_setPenSizeTo",
            "pen_changePenSizeBy",
            // ProcedureOpcode
            "procedures_definition", "procedures_prototype",
            "argument_reporter_string_number", "argument_reporter_boolean",
            // QuantumOpcode
            "quantum_entanglement", "quantum_entanglement_no_list",
            "quantum_entanglement_only_list", "quantum_measure",
            "quantum_superposition_no_list", "quantum_superposition_only_list",
            "quantum_superpositions",
            // SetStmtOpcode
            "data_setvariableto",
            // SpriteLookStmtOpcode
            "looks_show", "looks_hide", "looks_sayforsecs", "looks_say", "looks_thinkforsecs",
            "looks_think", "looks_switchcostumeto", "looks_nextcostume", "looks_changesizeby",
            "looks_setsizeto", "looks_gotofrontback", "looks_goforwardbackwardlayers",
            // SpriteMotionStmtOpcode
            "motion_movesteps", "motion_turnright", "motion_turnleft", "motion_gotoxy",
            "motion_goto", "motion_glideto", "motion_glidesecstoxy", "motion_pointindirection",
            "motion_pointtowards", "motion_changexby", "motion_changeyby", "motion_setx",
            "motion_sety", "motion_ifonedgebounce", "motion_setrotationstyle",
            "sensing_setdragmode",
            // TerminationStmtOpcode
            "control_delete_this_clone",
            // TextToSpeechOpcode
            "text2speech_setVoice", "text2speech_speakAndWait", "text2speech_setLanguage",
            // VideoSensingOpcode
            "videoSensing_whenMotionGreaterThan", "videoSensing_videoOn",
            "videoSensing_videoToggle", "videoSensing_setVideoTransparency",
            "videoSensing_menu_ATTRIBUTE", "videoSensing_menu_SUBJECT",
            "videoSensing_menu_VIDEO_STATE",
            // mblock EmotionStmtOpcode
            "emotion_look_up", "emotion_look_down", "emotion_look_left", "emotion_look_right",
            "emotion_look_around", "emotion_wink", "emotion_smile", "emotion_yeah",
            "emotion_naughty", "emotion_proud", "emotion_coquetry", "emotion_awkward",
            "emotion_exclaim", "emotion_aggrieved", "emotion_sad", "emotion_angry",
            "emotion_greeting", "emotion_sprint", "emotion_startle", "emotion_shiver",
            "emotion_dizzy", "emotion_sleepy", "emotion_sleeping", "emotion_revive",
            "emotion_agree", "emotion_deny",
            // mblock IRStmtOpcode
            "comm_send_ir", "comm_learn_with_time", "comm_send_learn_result", "send_ir",
            // mblock LEDMatrixStmtOpcode
            "show_led_matrix_face_with_time", "show_led_matrix_face",
            "show_led_matrix_face_position", "show_led_matrix_turn_off", "show_led_matrix",
            "show_led_matrix_string", "show_led_matrix_string_position",
            "show_led_matrix_position", "light_off_led_matrix_position",
            "toggle_led_matrix_position", "show_face_time", "show_face", "show_face_position",
            "show_text", "show_text_position", "show_number", "show_time", "show_face_off",
            // mblock LEDStmtOpcode
            "show_led_with_time", "show_led", "show_led_rgb", "turn_off_led",
            "rocky_show_led_color", "rocky_turn_off_led_color", "show_led_time",
            // mblock ResetStmtOpcode
            "reset_angle", "show_reset_time", "reset_timer",
            // mblock RobotMoveStmtOpcode
            "move_forward_with_time", "move_backward_with_time", "move_left_with_time",
            "move_right_with_time", "rocky_keep_absolute_forward",
            "rocky_keep_absolute_backward", "move_left_with_angle", "move_right_with_angle",
            "move", "move_with_motors", "move_stop", "forward_time", "backward_time",
            "turnleft_time", "turnright_time", "move_wheel_speed",
            // mblock SpeakerStmtOpcode
            "show_play_sound", "show_play_sound_wait", "show_stop_allsound",
            "show_play_note_with_string", "show_pause_note", "show_play_hz",
            "show_change_volume", "show_set_volume", "sound_play_note", "sound_play_hz",
            // mblock events that were not in EventOpcode list
            "event_whenflagclicked", "event_whenstageclicked", "event_whenthisspriteclicked",
            "event_whenbroadcastreceived", "event_whenbackdropswitchesto", "event_whengreaterthan",
            "event_whenkeypressed", "control_start_as_clone",
            "when_board_launch", "main", "when_board_shake", "when_board_tilt",
            "when_board_button", "when_volume_over", "when_brightness_less", "when_button_press",
            "quantum_whenSuperpositionStart", "quantum_whenEntanglementStart",
            "quantum_whenMeasured",
            // mblock expressions
            "detect_sound_volume", "detect_potentiometer", "detect_volume", "detect_lightness",
            "dump_energy", "detect_shaked_strength", "detect_gyro_roll_angle",
            "detect_gyro_pitch_angle", "detect_rotatex_angle", "detect_rotatey_angle",
            "detect_rotatez_angle", "detect_time", "rocky_detect_rgb",
            "rocky_detect_lightness", "rocky_detect_reflection", "rocky_detect_ir_reflection",
            "rocky_detect_grey", "detect_external_light", "detect_external_ultrasonic",
            "detect_external_linefollower", "detect_timer", "comm_receive_ir", "detect_ir",
            "event_led_matrix_position_is_light", "event_button_pressed",
            "event_connect_rocky", "event_is_shaked", "event_is_tilt", "event_is_orientate_to",
            "rocky_event_obstacles_ahead", "event_is_color", "event_external_linefollower",
            "event_board_button_pressed", "event_ir_remote"
        });
        // All expression/event/menu sets
        for (const auto& x : numExprOpcodes()) k.insert(x);
        for (const auto& x : stringExprOpcodes()) k.insert(x);
        for (const auto& x : boolExprOpcodes()) k.insert(x);
        for (const auto& x : eventOpcodes()) k.insert(x);
        for (const auto& x : menuOpcodes()) k.insert(x);
        return k;
    }();
    return s;
}

bool isKnownOpcode(const std::string& opcode) {
    std::string o = normalizeOpcode(opcode);
    return knownOpcodes().count(o) > 0;
}

void collectReachableDFS(const Target& t, const std::string& id,
                         std::unordered_set<std::string>& visited,
                         std::vector<const Block*>& out) {
    if (id.empty() || !visited.insert(id).second) return;
    const Block* b = t.getBlock(id);
    if (!b) return;
    out.push_back(b);
    for (const auto& [name, in] : b->inputs) {
        if (!in.blockId.empty()) collectReachableDFS(t, in.blockId, visited, out);
    }
    if (!b->next.empty()) collectReachableDFS(t, b->next, visited, out);
}

std::vector<const Block*> reachableBlocks(const Target& t) {
    std::vector<const Block*> out;
    std::unordered_set<std::string> visited;
    for (const auto& id : t.scripts) collectReachableDFS(t, id, visited, out);
    return out;
}

bool isVarStatement(const std::string& op) {
    return op == "data_setvariableto" || op == "data_changevariableby" ||
           op == "data_showvariable" || op == "data_hidevariable";
}

bool isListBlock(const std::string& op) {
    return op == "data_addtolist" || op == "data_deleteoflist" ||
           op == "data_deletealloflist" || op == "data_insertatlist" ||
           op == "data_replaceitemoflist" || op == "data_itemoflist" ||
           op == "data_itemnumoflist" || op == "data_lengthoflist" ||
           op == "data_listcontainsitem" || op == "data_showlist" ||
           op == "data_hidelist";
}

bool isListReporterOp(const std::string& op) {
    return op == "data_itemoflist" || op == "data_itemnumoflist" ||
           op == "data_lengthoflist" || op == "data_listcontainsitem";
}

bool isFixedAttributeName(const std::string& prop) {
    return prop == "y position" || prop == "x position" || prop == "direction" ||
           prop == "costume #" || prop == "costume name" || prop == "size" ||
           prop == "volume" || prop == "backdrop name" || prop == "backdrop #";
}

std::string fieldValue(const Block& b, const std::string& name) {
    return getFieldValue(b, name);
}

struct VarResolver {
    const Program& program;
    std::unordered_map<std::string, std::string> varOwner;
    std::unordered_map<std::string, std::string> listOwner;

    explicit VarResolver(const Program& p) : program(p) {
        for (const auto& t : program.targets) {
            for (const auto& [id, v] : t.variables) {
                (void)v;
                if (!id.empty()) varOwner.emplace(id, t.name);
            }
            for (const auto& [id, l] : t.lists) {
                (void)l;
                if (!id.empty()) listOwner.emplace(id, t.name);
            }
        }
    }

    std::string variableKey(const Target& current, const std::string& id,
                            const std::string& name) const {
        auto it = varOwner.find(id);
        const std::string& ownerName = it == varOwner.end() ? current.name : it->second;
        return "Var{" + ownerName + "}." + name;
    }

    std::string listKey(const Target& current, const std::string& id,
                        const std::string& name) const {
        auto it = listOwner.find(id);
        const std::string& ownerName = it == listOwner.end() ? current.name : it->second;
        return "List{" + ownerName + "}." + name;
    }
};

// ---------------------------------------------------------------------------
// Opcode categories used by simple block-count metrics
// ---------------------------------------------------------------------------

const std::unordered_set<std::string>& motionBlockOps() {
    static const std::unordered_set<std::string> s = {
        "motion_movesteps", "motion_turnright", "motion_turnleft", "motion_gotoxy",
        "motion_goto", "motion_glideto", "motion_glidesecstoxy", "motion_pointindirection",
        "motion_pointtowards", "motion_changexby", "motion_changeyby", "motion_setx",
        "motion_sety", "motion_ifonedgebounce", "motion_setrotationstyle",
        "motion_xposition", "motion_yposition", "motion_direction"
    };
    return s;
}

const std::unordered_set<std::string>& sensingBlockOps() {
    static const std::unordered_set<std::string> s = {
        "sensing_touchingobject", "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_distanceto", "sensing_askandwait", "sensing_answer", "sensing_keypressed",
        "sensing_mousex", "sensing_mousey", "sensing_mousedown", "sensing_setdragmode",
        "sensing_loudness", "sensing_timer", "sensing_resettimer", "sensing_of",
        "sensing_current", "sensing_dayssince2000", "sensing_username"
    };
    return s;
}

const std::unordered_set<std::string>& operatorBlockOps() {
    static const std::unordered_set<std::string> s = {
        "operator_add", "operator_subtract", "operator_multiply", "operator_divide",
        "operator_random", "operator_gt", "operator_lt", "operator_equals", "operator_and",
        "operator_or", "operator_not", "operator_join", "operator_letter_of", "operator_length",
        "operator_contains", "operator_mod", "operator_round", "operator_mathop"
    };
    return s;
}

const std::unordered_set<std::string>& soundBlockOps() {
    static const std::unordered_set<std::string> s = {
        "sound_playuntildone", "sound_play", "sound_cleareffects", "sound_stopallsounds",
        "sound_seteffectto", "sound_setvolumeto", "sound_changevolumeby",
        "sound_changeeffectby", "sound_volume"
    };
    return s;
}

const std::unordered_set<std::string>& penBlockOps() {
    static const std::unordered_set<std::string> s = {
        "pen_clear", "pen_stamp", "pen_penDown", "pen_penUp", "pen_setPenColorToColor",
        "pen_changePenColorParamBy", "pen_setPenColorParamTo", "pen_changePenSizeBy",
        "pen_setPenSizeTo"
    };
    return s;
}

const std::unordered_set<std::string>& musicBlockOps() {
    static const std::unordered_set<std::string> s = {
        "music_playDrumForBeats", "music_restForBeats", "music_playNoteForBeats",
        "music_setInstrument", "music_setTempo", "music_changeTempo", "music_getTempo"
    };
    return s;
}

const std::unordered_set<std::string>& ttsBlockOps() {
    static const std::unordered_set<std::string> s = {
        "text2speech_setVoice", "text2speech_speakAndWait", "text2speech_setLanguage"
    };
    return s;
}

double countMatchingBlocks(const Program& p,
                           const std::unordered_set<std::string>& ops) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const Block* b : reachableBlocks(t)) {
            if (!b || b->shadow) continue;
            if (ops.count(b->opcode)) count += 1.0;
        }
    }
    return count;
}

double metricMotionBlockCount(const Program& p) {
    return countMatchingBlocks(p, motionBlockOps());
}

double metricMusicBlockCount(const Program& p) {
    return countMatchingBlocks(p, musicBlockOps());
}

double metricMyBlocksBlockCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const Block* b : reachableBlocks(t)) {
            if (!b || b->shadow) continue;
            if (b->opcode == "procedures_definition" || b->opcode == "procedures_call" ||
                b->opcode == "argument_reporter_string_number" ||
                b->opcode == "argument_reporter_boolean") {
                count += 1.0;
            }
        }
    }
    return count;
}

double metricOperatorsBlockCount(const Program& p) {
    return countMatchingBlocks(p, operatorBlockOps());
}

double metricPenBlockCount(const Program& p) {
    return countMatchingBlocks(p, penBlockOps());
}

double metricProcedureCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const Block* b : reachableBlocks(t)) {
            if (b && !b->shadow && b->opcode == "procedures_definition") count += 1.0;
        }
    }
    return count;
}

double metricProgramUsingPen(const Program& p) {
    return std::min(1.0, metricPenBlockCount(p));
}

double metricSayHelloBlockCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const Block* b : reachableBlocks(t)) {
            if (!b || b->shadow || b->opcode != "looks_say") continue;
            const Input* msg = getInput(*b, "MESSAGE");
            if (!msg) continue;
            if (msg->isLiteral && msg->literalType == 10 && msg->literalValue == "Hello!") {
                count += 1.0;
            }
        }
    }
    return count;
}

double metricScriptCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
            if (b->opcode == "procedures_definition") continue;
            if (isEventOpcode(b->opcode)) {
                count += 1.0;
            } else if (isExpressionOpcode(b->opcode)) {
                // Loose reporter blocks are ExpressionStmt scripts and are not counted.
            } else {
                count += 1.0;
            }
        }
    }
    return count;
}

double metricSensingBlockCount(const Program& p) {
    return countMatchingBlocks(p, sensingBlockOps());
}

double metricSoundBlockCount(const Program& p) {
    return countMatchingBlocks(p, soundBlockOps());
}

double metricSpriteCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        if (!t.isStage) count += 1.0;
    }
    return count;
}

double metricTextToSpeechBlockCount(const Program& p) {
    return countMatchingBlocks(p, ttsBlockOps());
}

double metricTranslateBlockCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const Block* b : reachableBlocks(t)) {
            if (!b || b->shadow) continue;
            if (b->opcode == "translate_getTranslate" || b->opcode == "translate_getViewerLanguage") {
                count += 1.0;
            }
        }
    }
    return count;
}

double metricUndefinedBlockCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const Block* b : reachableBlocks(t)) {
            if (!b || b->shadow) continue;
            if (!isKnownOpcode(b->opcode)) count += 1.0;
        }
    }
    return count;
}

// ---------------------------------------------------------------------------
// Statement / weighted-method metrics
// ---------------------------------------------------------------------------

double countStatementChain(const Target& t, const std::string& startId);

double countStatementsInSubstacks(const Target& t, const Block& b) {
    double count = 0;
    auto s1 = b.inputs.find("SUBSTACK");
    if (s1 != b.inputs.end() && !s1->second.blockId.empty()) {
        count += countStatementChain(t, s1->second.blockId);
    }
    auto s2 = b.inputs.find("SUBSTACK2");
    if (s2 != b.inputs.end() && !s2->second.blockId.empty()) {
        count += countStatementChain(t, s2->second.blockId);
    }
    return count;
}

double countStatementChain(const Target& t, const std::string& startId) {
    double count = 0;
    std::string id = startId;
    std::unordered_set<std::string> visited;
    while (!id.empty() && visited.insert(id).second) {
        const Block* b = t.getBlock(id);
        if (!b) break;
        if (b->shadow || isMenuOpcode(b->opcode)) break;
        if (isExpressionOpcode(b->opcode) || isEventOpcode(b->opcode) ||
            b->opcode == "procedures_definition" || b->opcode == "procedures_prototype") {
            break;
        }
        count += 1.0;
        count += countStatementsInSubstacks(t, *b);
        id = b->next;
    }
    return count;
}

double metricStatementCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
            if (b->opcode == "procedures_definition") {
                count += 1.0;
                count += countStatementChain(t, b->next);
            } else if (isEventOpcode(b->opcode)) {
                count += 1.0;
                count += countStatementChain(t, b->next);
            } else if (isExpressionOpcode(b->opcode)) {
                // Loose reporter: ExpressionStmt is explicitly ignored.
            } else {
                count += countStatementChain(t, sid);
            }
        }
    }
    return count;
}

const std::unordered_set<std::string>& weightedControlOps() {
    static const std::unordered_set<std::string> s = {
        "control_if", "control_if_else", "control_wait_until", "control_repeat_until",
        "control_forever", "control_repeat"
    };
    return s;
}

double countControlsInChain(const Target& t, const std::string& startId) {
    double count = 0;
    std::string id = startId;
    std::unordered_set<std::string> visited;
    while (!id.empty() && visited.insert(id).second) {
        const Block* b = t.getBlock(id);
        if (!b) break;
        if (b->shadow || isMenuOpcode(b->opcode)) break;
        if (isExpressionOpcode(b->opcode) || isEventOpcode(b->opcode) ||
            b->opcode == "procedures_definition" || b->opcode == "procedures_prototype") {
            break;
        }
        if (weightedControlOps().count(b->opcode)) count += 1.0;
        for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
            auto it = b->inputs.find(key);
            if (it != b->inputs.end() && !it->second.blockId.empty()) {
                count += countControlsInChain(t, it->second.blockId);
            }
        }
        id = b->next;
    }
    return count;
}

double metricWeightedMethodCountImpl(const Program& p, bool strict) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
            if (b->opcode == "procedures_definition") {
                count += 1.0;
                count += countControlsInChain(t, b->next);
            } else if (isEventOpcode(b->opcode)) {
                count += 1.0;
                count += countControlsInChain(t, b->next);
            } else if (isExpressionOpcode(b->opcode)) {
                if (!strict) count += 1.0;
            } else {
                if (!strict) {
                    count += 1.0;
                    count += countControlsInChain(t, sid);
                }
            }
        }
    }
    return count;
}

double metricWeightedMethodCount(const Program& p) {
    return metricWeightedMethodCountImpl(p, false);
}

double metricWeightedMethodCountStrict(const Program& p) {
    return metricWeightedMethodCountImpl(p, true);
}

// ---------------------------------------------------------------------------
// Variable metrics
// ---------------------------------------------------------------------------

void vcExpr(const Target& t, const Block& b, std::unordered_set<std::string>& names);

void vcExpr(const Target& t, const Block& b, std::unordered_set<std::string>& names) {
    if (b.shadow || isMenuOpcode(b.opcode)) return;
    if (b.opcode == "sensing_of") {
        std::string prop = fieldValue(b, "PROPERTY");
        if (!prop.empty() && !isFixedAttributeName(prop)) names.insert(prop);
    } else if (isVarStatement(b.opcode)) {
        std::string name = fieldValue(b, "VARIABLE");
        if (!name.empty()) names.insert(name);
    } else if (isListBlock(b.opcode)) {
        std::string name = fieldValue(b, "LIST");
        if (!name.empty()) names.insert(name);
    }
    for (const auto& [key, in] : b.inputs) {
        if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
        if (in.isLiteral && (in.literalType == 12 || in.literalType == 13)) {
            names.insert(in.literalValue);
        } else if (!in.isLiteral && !in.blockId.empty()) {
            const Block* child = t.getBlock(in.blockId);
            if (child) vcExpr(t, *child, names);
        }
    }
}

void vcStmtChain(const Target& t, const std::string& startId,
                 std::unordered_set<std::string>& names) {
    std::string id = startId;
    std::unordered_set<std::string> visited;
    while (!id.empty() && visited.insert(id).second) {
        const Block* b = t.getBlock(id);
        if (!b) break;
        if (b->shadow || isMenuOpcode(b->opcode)) break;
        if (isVarStatement(b->opcode)) {
            std::string name = fieldValue(*b, "VARIABLE");
            if (!name.empty()) names.insert(name);
        } else if (isListBlock(b->opcode)) {
            std::string name = fieldValue(*b, "LIST");
            if (!name.empty()) names.insert(name);
        }
        for (const auto& [key, in] : b->inputs) {
            if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
            if (in.isLiteral && (in.literalType == 12 || in.literalType == 13)) {
                names.insert(in.literalValue);
            } else if (!in.isLiteral && !in.blockId.empty()) {
                const Block* child = t.getBlock(in.blockId);
                if (child) vcExpr(t, *child, names);
            }
        }
        for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
            auto it = b->inputs.find(key);
            if (it != b->inputs.end() && !it->second.blockId.empty()) {
                vcStmtChain(t, it->second.blockId, names);
            }
        }
        id = b->next;
    }
}

double metricVariableCount(const Program& p) {
    std::unordered_set<std::string> names;
    for (const auto& t : p.targets) {
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
            if (b->opcode == "procedures_definition") {
                vcStmtChain(t, b->next, names);
            } else if (isEventOpcode(b->opcode)) {
                vcExpr(t, *b, names);
                vcStmtChain(t, b->next, names);
            } else if (isExpressionOpcode(b->opcode)) {
                vcExpr(t, *b, names);
            } else {
                vcStmtChain(t, sid, names);
            }
        }
    }
    return static_cast<double>(names.size());
}

void vucInput(const Target& t, const Input& in, double& count);

void vucExpr(const Target& t, const Block& b, double& count) {
    if (b.shadow || isMenuOpcode(b.opcode)) return;
    if (b.opcode == "sensing_of") {
        auto it = b.inputs.find("OBJECT");
        if (it != b.inputs.end()) vucInput(t, it->second, count);
        return;
    }
    if (b.opcode == "data_showvariable" || b.opcode == "data_hidevariable") return;
    if (b.opcode == "data_setvariableto" || b.opcode == "data_changevariableby") {
        auto it = b.inputs.find("VALUE");
        if (it != b.inputs.end()) vucInput(t, it->second, count);
        return;
    }
    if (b.opcode == "argument_reporter_string_number" ||
        b.opcode == "argument_reporter_boolean") {
        return;
    }
    for (const auto& [key, in] : b.inputs) {
        if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
        vucInput(t, in, count);
    }
}

void vucInput(const Target& t, const Input& in, double& count) {
    if (in.isLiteral) {
        if (in.literalType == 12) count += 1.0;
        return;
    }
    if (in.blockId.empty()) return;
    const Block* b = t.getBlock(in.blockId);
    if (!b) return;
    vucExpr(t, *b, count);
}

void vucStmtChain(const Target& t, const std::string& startId, double& count) {
    std::string id = startId;
    std::unordered_set<std::string> visited;
    while (!id.empty() && visited.insert(id).second) {
        const Block* b = t.getBlock(id);
        if (!b) break;
        if (b->shadow || isMenuOpcode(b->opcode)) break;
        if (b->opcode == "data_showvariable" || b->opcode == "data_hidevariable") {
            // NOP
        } else if (b->opcode == "data_setvariableto" || b->opcode == "data_changevariableby") {
            auto it = b->inputs.find("VALUE");
            if (it != b->inputs.end()) vucInput(t, it->second, count);
        } else if (b->opcode == "sensing_of") {
            vucExpr(t, *b, count);
        } else {
            for (const auto& [key, in] : b->inputs) {
                if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
                vucInput(t, in, count);
            }
        }
        for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
            auto it = b->inputs.find(key);
            if (it != b->inputs.end() && !it->second.blockId.empty()) {
                vucStmtChain(t, it->second.blockId, count);
            }
        }
        id = b->next;
    }
}

double metricVariableUseCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
            if (b->opcode == "procedures_definition") {
                vucStmtChain(t, b->next, count);
            } else if (isEventOpcode(b->opcode)) {
                for (const auto& [key, in] : b->inputs) {
                    if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
                    vucInput(t, in, count);
                }
                vucStmtChain(t, b->next, count);
            } else if (isExpressionOpcode(b->opcode)) {
                vucExpr(t, *b, count);
            } else {
                vucStmtChain(t, sid, count);
            }
        }
    }
    return count;
}

void vbcInput(const Target& t, const Input& in, double& count);

void vbcExpr(const Target& t, const Block& b, double& count) {
    if (b.shadow || isMenuOpcode(b.opcode)) return;
    if (b.opcode == "sensing_of") {
        std::string prop = fieldValue(b, "PROPERTY");
        if (!prop.empty() && !isFixedAttributeName(prop)) count += 1.0;
        auto it = b.inputs.find("OBJECT");
        if (it != b.inputs.end()) vbcInput(t, it->second, count);
        return;
    }
    if (isListReporterOp(b.opcode)) count += 1.0;
    if (b.opcode == "data_itemoflist") {
        auto it = b.inputs.find("INDEX");
        if (it != b.inputs.end()) vbcInput(t, it->second, count);
        return;
    }
    if (b.opcode == "data_itemnumoflist") {
        auto it = b.inputs.find("ITEM");
        if (it != b.inputs.end()) vbcInput(t, it->second, count);
        return;
    }
    if (b.opcode == "data_lengthoflist") return;
    if (b.opcode == "data_listcontainsitem") {
        auto it = b.inputs.find("ITEM");
        if (it != b.inputs.end()) vbcInput(t, it->second, count);
        return;
    }
    for (const auto& [key, in] : b.inputs) {
        if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
        vbcInput(t, in, count);
    }
}

void vbcInput(const Target& t, const Input& in, double& count) {
    if (in.isLiteral) {
        if (in.literalType == 12 || in.literalType == 13) count += 1.0;
        return;
    }
    if (in.blockId.empty()) return;
    const Block* b = t.getBlock(in.blockId);
    if (!b) return;
    vbcExpr(t, *b, count);
}

void vbcStmtChain(const Target& t, const std::string& startId, double& count) {
    std::string id = startId;
    std::unordered_set<std::string> visited;
    while (!id.empty() && visited.insert(id).second) {
        const Block* b = t.getBlock(id);
        if (!b) break;
        if (b->shadow || isMenuOpcode(b->opcode)) break;
        if (isVarStatement(b->opcode) || isListBlock(b->opcode)) count += 1.0;
        if (b->opcode == "data_showvariable" || b->opcode == "data_hidevariable" ||
            b->opcode == "data_showlist" || b->opcode == "data_hidelist" ||
            b->opcode == "data_deletealloflist" || b->opcode == "data_lengthoflist") {
            // No expression children visited by the corresponding visitor methods.
        } else if (b->opcode == "data_addtolist" || b->opcode == "data_replaceitemoflist" ||
                   b->opcode == "data_insertatlist") {
            for (const char* key : {"ITEM", "INDEX"}) {
                auto it = b->inputs.find(key);
                if (it != b->inputs.end()) vbcInput(t, it->second, count);
            }
        } else if (b->opcode == "data_deleteoflist" || b->opcode == "data_itemoflist") {
            auto it = b->inputs.find("INDEX");
            if (it != b->inputs.end()) vbcInput(t, it->second, count);
        } else if (b->opcode == "data_itemnumoflist" || b->opcode == "data_listcontainsitem") {
            auto it = b->inputs.find("ITEM");
            if (it != b->inputs.end()) vbcInput(t, it->second, count);
        } else if (b->opcode == "data_setvariableto" || b->opcode == "data_changevariableby") {
            auto it = b->inputs.find("VALUE");
            if (it != b->inputs.end()) vbcInput(t, it->second, count);
        } else if (b->opcode == "sensing_of") {
            vbcExpr(t, *b, count);
        } else {
            for (const auto& [key, in] : b->inputs) {
                if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
                vbcInput(t, in, count);
            }
        }
        for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
            auto it = b->inputs.find(key);
            if (it != b->inputs.end() && !it->second.blockId.empty()) {
                vbcStmtChain(t, it->second.blockId, count);
            }
        }
        id = b->next;
    }
}

double metricVariablesBlockCount(const Program& p) {
    double count = 0;
    for (const auto& t : p.targets) {
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
            if (b->opcode == "procedures_definition") {
                vbcStmtChain(t, b->next, count);
            } else if (isEventOpcode(b->opcode)) {
                for (const auto& [key, in] : b->inputs) {
                    if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
                    vbcInput(t, in, count);
                }
                vbcStmtChain(t, b->next, count);
            } else if (isExpressionOpcode(b->opcode)) {
                vbcExpr(t, *b, count);
            } else {
                vbcStmtChain(t, sid, count);
            }
        }
    }
    return count;
}

// ---------------------------------------------------------------------------
// TokenEntropy
// ---------------------------------------------------------------------------

struct Hash128 {
    uint64_t lo = 0;
    uint64_t hi = 0;
    bool operator==(const Hash128& o) const { return lo == o.lo && hi == o.hi; }
};

struct Hash128Hasher {
    size_t operator()(const Hash128& h) const noexcept {
        return static_cast<size_t>(h.lo ^ (h.hi * 0x9e3779b97f4a7c15ULL));
    }
};

struct LBNode;

// Copying an LBNodeList shares the immutable child vector. Assigning
// walk = children therefore cannot deep-copy the whole subtree.
struct LBNodeList {
    std::shared_ptr<std::vector<LBNode>> storage;

    LBNodeList() = default;
    LBNodeList(const LBNodeList&) = default;
    LBNodeList& operator=(const LBNodeList&) = default;
    LBNodeList(LBNodeList&&) noexcept = default;
    LBNodeList& operator=(LBNodeList&&) noexcept = default;

    static LBNodeList fromVector(std::vector<LBNode> v);
    void push_back(LBNode node);
    size_t size() const;
    const LBNode& back() const;
    const std::vector<LBNode>& items() const;
    auto begin() const { return items().begin(); }
    auto end() const { return items().end(); }
};

struct LBNode {
    std::string kind;
    std::string value;
    LBNodeList children;
    LBNodeList walk;
    bool emitSelf = false;
    mutable Hash128 cachedHash;
    mutable bool hashCached = false;
};

inline LBNodeList LBNodeList::fromVector(std::vector<LBNode> v) {
    LBNodeList list;
    list.storage = std::make_shared<std::vector<LBNode>>(std::move(v));
    return list;
}

inline void LBNodeList::push_back(LBNode node) {
    if (!storage) storage = std::make_shared<std::vector<LBNode>>();
    storage->push_back(std::move(node));
}

inline size_t LBNodeList::size() const {
    return storage ? storage->size() : 0;
}

inline const LBNode& LBNodeList::back() const {
    return storage->back();
}

inline const std::vector<LBNode>& LBNodeList::items() const {
    static const std::vector<LBNode> empty;
    return storage ? *storage : empty;
}

inline void hashMixBytes(Hash128& h, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h.lo ^= p[i];
        h.lo *= 0x100000001b3ULL;
        h.hi ^= p[i];
        h.hi *= 0x9e3779b97f4a7c15ULL;
        h.hi = (h.hi << 13) | (h.hi >> 51);
    }
}

inline void hashMixU64(Hash128& h, uint64_t v) {
    hashMixBytes(h, &v, sizeof(v));
}

Hash128 lbHash(const LBNode& n) {
    if (n.hashCached) return n.cachedHash;
    Hash128 h{0xcbf29ce484222325ULL, 0x84222325cbf29ce4ULL};
    hashMixU64(h, n.kind.size());
    hashMixBytes(h, n.kind.data(), n.kind.size());
    hashMixU64(h, n.value.size());
    hashMixBytes(h, n.value.data(), n.value.size());
    hashMixU64(h, n.children.size());
    for (const auto& c : n.children) {
        Hash128 ch = lbHash(c);
        hashMixU64(h, ch.lo);
        hashMixU64(h, ch.hi);
    }
    n.cachedHash = h;
    n.hashCached = true;
    return h;
}

std::string lbKey(const LBNode& n) {
    Hash128 h = lbHash(n);
    static const char kHex[] = "0123456789abcdef";
    std::string out(32, '0');
    for (int i = 0; i < 16; ++i) {
        out[i] = kHex[(h.lo >> (60 - i * 4)) & 0xf];
        out[16 + i] = kHex[(h.hi >> (60 - i * 4)) & 0xf];
    }
    return out;
}

void lbEmit(const LBNode& n, std::unordered_map<Hash128, long long, Hash128Hasher>& counts) {
    if (n.emitSelf) counts[lbHash(n)]++;
    for (const auto& c : n.walk) lbEmit(c, counts);
}

std::string doubleBitsKey(double d) {
    if (std::isnan(d)) return "NaN";
    uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof(bits));
    std::ostringstream oss;
    oss << std::hex << bits;
    return oss.str();
}

bool isNumberLike(const std::string& text) {
    if (text.empty()) return false;
    std::string trimmed = text;
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front())))
        trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back())))
        trimmed.pop_back();
    char* end = nullptr;
    std::strtod(text.c_str(), &end);
    if (end && *end == '\0' && end != text.c_str()) return true;
    if (trimmed.empty()) return false;
    for (char c : trimmed) {
        if (!(std::isdigit(static_cast<unsigned char>(c)) || c == 'e' || c == 'E' ||
              c == '.' || c == '+' || c == '-')) {
            return false;
        }
    }
    return true;
}

class Tokenizer {
public:
    explicit Tokenizer(const Program& program) : p(program), resolver{program} {}

    double calculate() {
        for (const auto& t : p.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || b->shadow || isMenuOpcode(b->opcode)) continue;
                if (b->opcode == "procedures_definition") {
                    emitProcedure(t, *b);
                } else if (isEventOpcode(b->opcode)) {
                    emitScriptWithEvent(t, *b);
                } else {
                    emitNeverScript(t, *b);
                }
            }
        }
        long long total = 0;
        for (const auto& [k, c] : counts) total += c;
        if (total <= 0) return 0.0;
        double entropy = 0.0;
        for (const auto& [k, c] : counts) {
            double pval = static_cast<double>(c) / static_cast<double>(total);
            if (pval > 0.0) entropy -= pval * (std::log(pval) / std::log(2.0));
        }
        return entropy;
    }

private:
    const Program& p;
    VarResolver resolver;
    std::unordered_map<Hash128, long long, Hash128Hasher> counts;

    void add(const LBNode& n) { lbEmit(n, counts); }

    LBNode litToken(const std::string& kind, const std::string& value) const {
        LBNode n;
        n.kind = kind;
        n.value = value;
        n.emitSelf = true;
        return n;
    }

    LBNode makeNum(double d) const {
        return litToken("NumberLiteral", doubleBitsKey(d));
    }

    LBNode makeString(const std::string& s) const {
        return litToken("StringLiteral", s);
    }

    LBNode makeBool(bool v) const {
        return litToken("BoolLiteral", v ? "true" : "false");
    }

    LBNode makeColor(const std::string& s) const {
        return litToken("ColorLiteral", s);
    }

    LBNode makeQualifiedVar(const Target& t, const std::string& id,
                            const std::string& name) const {
        LBNode n;
        n.kind = "Qualified";
        n.value = resolver.variableKey(t, id, name) + "|var";
        n.emitSelf = true;
        return n;
    }

    LBNode makeQualifiedList(const Target& t, const std::string& id,
                             const std::string& name) const {
        LBNode n;
        n.kind = "Qualified";
        n.value = resolver.listKey(t, id, name) + "|list";
        n.emitSelf = true;
        return n;
    }

    LBNode makeParameter(const std::string& name) const {
        LBNode n;
        n.kind = "Parameter";
        n.value = name;
        n.emitSelf = true;
        return n;
    }

    LBNode makeStrId(const std::string& name) const {
        LBNode n;
        n.kind = "StrId";
        n.value = name;
        n.emitSelf = true;
        return n;
    }

    LBNode makeVariableProperty(const std::string& name) const {
        LBNode n;
        n.kind = "Variable";
        n.value = name;
        n.emitSelf = true;
        return n;
    }

    LBNode makeTokenLeaf(const std::string& kind, const std::string& value) const {
        return litToken(kind, value);
    }

    LBNode wrapExprNode(const std::string& kind, const std::string& opcode,
                        std::vector<LBNode> children, bool emitSelf = true) const {
        LBNode n;
        n.kind = kind;
        n.value = opcode;
        n.children = LBNodeList::fromVector(std::move(children));
        n.walk = n.children;
        n.emitSelf = emitSelf;
        return n;
    }

    LBNode asWrapper(const std::string& kind, LBNode child) const {
        LBNode n;
        n.kind = kind;
        n.children.push_back(std::move(child));
        n.walk = n.children;
        n.emitSelf = false;
        return n;
    }

    int keyCode(const std::string& keyValue) const {
        if (keyValue == "space") return 32;
        if (keyValue == "left arrow") return 37;
        if (keyValue == "up arrow") return 38;
        if (keyValue == "right arrow") return 39;
        if (keyValue == "down arrow") return 40;
        if (keyValue == "any") return 0;
        if (!keyValue.empty()) return static_cast<unsigned char>(keyValue[0]);
        return 0;
    }

    LBNode convertLiteralAsNumber(const Input& in) const {
        if (in.literalType == 4 || in.literalType == 5 || in.literalType == 6 ||
            in.literalType == 7 || in.literalType == 8) {
            char* end = nullptr;
            double d = std::strtod(in.literalValue.c_str(), &end);
            if (end && *end == '\0' && end != in.literalValue.c_str()) {
                return makeNum(d);
            }
            return asWrapper("AsNumber", makeString(in.literalValue));
        }
        if (in.literalType == 10) {
            if (isNumberLike(in.literalValue)) {
                char* end = nullptr;
                double d = std::strtod(in.literalValue.c_str(), &end);
                if (end && *end == '\0' && end != in.literalValue.c_str()) {
                    return makeNum(d);
                }
            }
            return asWrapper("AsNumber", makeString(in.literalValue));
        }
        if (in.literalType == 9) {
            return asWrapper("AsNumber", makeColor(in.literalValue));
        }
        return LBNode{};
    }

    LBNode convertLiteralAsString(const Input& in) const {
        if (in.literalType == 10) return makeString(in.literalValue);
        if (in.literalType == 9) return makeString(in.literalValue);
        if (in.literalType == 11) return makeString(in.literalValue);
        return LBNode{};
    }

    LBNode convertLiteralAsBool(const Input& in) const {
        bool v = false;
        if (in.literalType == 10) v = (in.literalValue == "true");
        else if (in.literalType == 4 || in.literalType == 5 || in.literalType == 6 ||
                 in.literalType == 7 || in.literalType == 8) {
            char* end = nullptr;
            double d = std::strtod(in.literalValue.c_str(), &end);
            v = (d == 0.0);
        }
        return makeBool(v);
    }

    LBNode convertLiteralAsData(const Input& in, const Target& t) const {
        if (in.literalType == 12) {
            return makeQualifiedVar(t, in.literalId, in.literalValue);
        }
        if (in.literalType == 13) {
            return makeQualifiedList(t, in.literalId, in.literalValue);
        }
        return LBNode{};
    }

    LBNode convertMenuElementChoice(const Target& t, const std::string&,
                                    const std::string& inputName, const Input& in) const {
        // Input points at a shadow menu block, or contains a literal.
        if (!in.blockId.empty()) {
            const Block* menu = t.getBlock(in.blockId);
            if (menu && menu->shadow) {
                std::string fieldName = inputName;
                std::string val = fieldValue(*menu, fieldName);
                if (val.empty()) {
                    // Fall back to first field.
                    if (!menu->fields.empty()) val = menu->fields.begin()->second.value;
                }
                LBNode n;
                n.kind = "ElementChoice";
                n.value = "WithExpr:StrId:" + val;
                n.emitSelf = true;
                return n;
            }
        }
        if (in.isLiteral && (in.literalType == 10 || in.literalType == 11)) {
            LBNode n;
            n.kind = "ElementChoice";
            n.value = "WithExpr:StrId:" + in.literalValue;
            n.emitSelf = true;
            return n;
        }
        if (!in.blockId.empty()) {
            const Block* expr = t.getBlock(in.blockId);
            if (expr) {
                LBNode child = convertExprBlock(t, *expr, Ctx::Generic);
                LBNode n;
                n.kind = "ElementChoice";
                n.value = "WithExpr:" + lbKey(child);
                n.emitSelf = true;
                return n;
            }
        }
        LBNode n;
        n.kind = "ElementChoice";
        n.value = "WithExpr:empty";
        n.emitSelf = true;
        return n;
    }

    enum class Ctx { Generic, Num, Str, Bool, Comparable, Color, Key, Position, Touchable, CloneChoice, Sound };

    LBNode convertPositionInput(const Target& t, const Block&,
                                const std::string& inputName, const Input& in) const {
        if (!in.blockId.empty()) {
            const Block* menu = t.getBlock(in.blockId);
            if (menu && menu->shadow) {
                std::string val = fieldValue(*menu, inputName);
                if (val.empty() && !menu->fields.empty()) val = menu->fields.begin()->second.value;
                LBNode n;
                if (val == "_mouse_") {
                    n.kind = "MousePos";
                    n.value = "";
                } else if (val == "_random_") {
                    n.kind = "RandomPos";
                    n.value = "";
                } else {
                    n.kind = "FromExpression";
                    n.value = "StrId:" + val;
                }
                n.emitSelf = true;
                return n;
            }
            const Block* expr = t.getBlock(in.blockId);
            if (expr) {
                LBNode child = convertExprBlock(t, *expr, Ctx::Str);
                LBNode n;
                n.kind = "FromExpression";
                n.value = lbKey(child);
                n.emitSelf = true;
                return n;
            }
        }
        LBNode n;
        n.kind = "FromExpression";
        if (in.isLiteral && (in.literalType == 10 || in.literalType == 11)) {
            n.value = "StrId:" + in.literalValue;
        } else {
            n.value = "empty";
        }
        n.emitSelf = true;
        return n;
    }

    LBNode convertTouchableInput(const Target& t, const Block&, const Input& in) const {
        if (!in.blockId.empty()) {
            const Block* menu = t.getBlock(in.blockId);
            if (menu && menu->shadow) {
                std::string val = fieldValue(*menu, "TOUCHINGOBJECTMENU");
                if (val.empty() && !menu->fields.empty()) val = menu->fields.begin()->second.value;
                LBNode n;
                if (val == "_mouse_") {
                    n.kind = "MousePointer";
                    n.emitSelf = true;
                } else if (val == "_edge_") {
                    n.kind = "Edge";
                    n.emitSelf = true;
                } else {
                    n.kind = "SpriteTouchable";
                    n.value = val;
                    n.emitSelf = true;
                }
                return n;
            }
            const Block* expr = t.getBlock(in.blockId);
            if (expr) {
                LBNode child = convertExprBlock(t, *expr, Ctx::Generic);
                LBNode n;
                n.kind = "AsTouchable";
                n.children.push_back(std::move(child));
                n.walk = n.children;
                n.emitSelf = false;
                return n;
            }
        }
        LBNode n;
        n.kind = "SpriteTouchable";
        n.value = in.literalValue;
        n.emitSelf = true;
        return n;
    }

    LBNode convertKeyInput(const Target& t, const Block& parent, const Input& in) const {
        if (!in.blockId.empty()) {
            const Block* menu = t.getBlock(in.blockId);
            if (menu && menu->shadow) {
                std::string val = fieldValue(*menu, "KEY_OPTION");
                if (val.empty() && !menu->fields.empty()) val = menu->fields.begin()->second.value;
                LBNode n;
                n.kind = "Key";
                n.value = std::to_string(keyCode(val));
                n.emitSelf = true;
                return n;
            }
            const Block* expr = t.getBlock(in.blockId);
            if (expr) {
                LBNode child = convertExprBlock(t, *expr, Ctx::Num);
                LBNode n;
                n.kind = "Key";
                n.children.push_back(std::move(child));
                n.emitSelf = true;
                return n;
            }
        }
        std::string keyVal = in.isLiteral ? in.literalValue : getFieldValue(parent, "KEY_OPTION");
        LBNode n;
        n.kind = "Key";
        n.value = std::to_string(keyCode(keyVal));
        n.emitSelf = true;
        return n;
    }

    LBNode convertColorInput(const Target& t, const Block&, const Input& in) const {
        if (in.isLiteral && in.literalType == 9) {
            return makeColor(in.literalValue);
        }
        if (!in.blockId.empty()) {
            const Block* expr = t.getBlock(in.blockId);
            if (expr) {
                LBNode child = convertExprBlock(t, *expr, Ctx::Num);
                LBNode n;
                n.kind = "FromNumber";
                n.children.push_back(std::move(child));
                n.walk = n.children;
                n.emitSelf = false;
                return n;
            }
        }
        return LBNode{};
    }

    Ctx inputContext(const std::string& opcode, const std::string& inputName) const {
        if (inputName == "SUBSTACK" || inputName == "SUBSTACK2" || inputName == "custom_block")
            return Ctx::Generic;
        if (opcode == "looks_say" || opcode == "looks_sayforsecs" || opcode == "looks_think" ||
            opcode == "looks_thinkforsecs") {
            if (inputName == "MESSAGE") return Ctx::Str;
            if (inputName == "SECS") return Ctx::Num;
        }
        if (opcode == "sensing_askandwait" && inputName == "QUESTION") return Ctx::Str;
        if (opcode == "data_setvariableto" && inputName == "VALUE") return Ctx::Generic;
        if (opcode == "data_changevariableby" && inputName == "VALUE") return Ctx::Num;
        if (opcode == "data_addtolist" && inputName == "ITEM") return Ctx::Str;
        if (opcode == "data_insertatlist") {
            if (inputName == "ITEM") return Ctx::Str;
            if (inputName == "INDEX") return Ctx::Num;
        }
        if (opcode == "data_replaceitemoflist") {
            if (inputName == "ITEM") return Ctx::Str;
            if (inputName == "INDEX") return Ctx::Num;
        }
        if (opcode == "data_deleteoflist" && inputName == "INDEX") return Ctx::Num;
        if (opcode == "data_itemoflist" && inputName == "INDEX") return Ctx::Num;
        if (opcode == "data_itemnumoflist" && inputName == "ITEM") return Ctx::Generic;
        if (opcode == "data_listcontainsitem" && inputName == "ITEM") return Ctx::Str;
        if (opcode == "operator_join") return Ctx::Str;
        if (opcode == "operator_letter_of") {
            return inputName == "LETTER" ? Ctx::Num : Ctx::Str;
        }
        if (opcode == "operator_length") return Ctx::Str;
        if (opcode == "operator_contains") return Ctx::Str;
        if (opcode == "operator_gt" || opcode == "operator_lt" || opcode == "operator_equals")
            return Ctx::Comparable;
        if (opcode == "operator_and" || opcode == "operator_or" || opcode == "operator_not")
            return Ctx::Bool;
        if (opcode == "sensing_keypressed" && inputName == "KEY_OPTION") return Ctx::Key;
        if (opcode == "control_if" || opcode == "control_if_else" || opcode == "control_repeat_until" ||
            opcode == "control_wait_until") {
            if (inputName == "CONDITION") return Ctx::Bool;
        }
        if (opcode == "control_repeat" && inputName == "TIMES") return Ctx::Num;
        if (opcode == "control_wait" && inputName == "DURATION") return Ctx::Num;
        if (opcode == "control_create_clone_of" && inputName == "CLONE_OPTION")
            return Ctx::CloneChoice;
        if (opcode == "motion_goto" || opcode == "motion_glideto" || opcode == "motion_pointtowards" ||
            opcode == "sensing_distanceto") {
            if (inputName == "TO" || inputName == "TOWARDS" || inputName == "DISTANCETOMENU")
                return Ctx::Position;
        }
        if (opcode == "sensing_touchingobject" && inputName == "TOUCHINGOBJECTMENU")
            return Ctx::Touchable;
        if (opcode == "sensing_touchingcolor" || opcode == "sensing_coloristouchingcolor") {
            if (inputName == "COLOR" || inputName == "COLOR2") return Ctx::Color;
        }
        if (opcode == "looks_switchcostumeto" && inputName == "COSTUME") return Ctx::Sound;
        if ((opcode == "looks_switchbackdropto" || opcode == "looks_switchbackdroptoandwait") &&
            inputName == "BACKDROP")
            return Ctx::Sound;
        if ((opcode == "sound_play" || opcode == "sound_playuntildone") &&
            inputName == "SOUND_MENU")
            return Ctx::Sound;
        if (opcode == "event_broadcast" || opcode == "event_broadcastandwait")
            return Ctx::Str;
        if (opcode == "pen_setPenColorToColor" && inputName == "COLOR") return Ctx::Color;
        if (opcode == "motion_setrotationstyle" || opcode == "looks_gotofrontback" ||
            opcode == "looks_goforwardbackwardlayers") {
            // fields only
        }
        if (opcode == "pen_setPenColorParamTo" || opcode == "pen_changePenColorParamBy") {
            if (inputName == "COLOR_PARAM") return Ctx::Str;
            if (inputName == "VALUE") return Ctx::Num;
        }
        if (opcode == "data_setvariableto" || opcode == "control_create_clone_of") {}
        if (opcode == "operator_mathop" || opcode == "operator_round" ||
            opcode == "operator_random" || opcode == "operator_add" ||
            opcode == "operator_subtract" || opcode == "operator_multiply" ||
            opcode == "operator_divide" || opcode == "operator_mod") {
            return Ctx::Num;
        }
        if (opcode == "sensing_of" && inputName == "OBJECT") return Ctx::Generic;
        // Numeric statement inputs.
        static const std::unordered_set<std::string> numInputs = {
            "STEPS", "DEGREES", "X", "Y", "SECS", "DX", "DY", "DIRECTION", "CHANGE",
            "SIZE", "VOLUME", "VALUE_NUM", "TIMES", "DURATION", "NUM", "NUM1", "NUM2",
            "FROM", "TO_NUM", "BEATS", "TEMPO", "HUE", "TRANSPARENCY", "NUMBER", "NUMBER1",
            "NUMBER2", "X_AXIS", "Y_AXIS", "TIME", "ANGLE", "POWER", "POWER_LEFT",
            "POWER_RIGHT", "LEFT_POWER", "RIGHT_POWER", "HZ"
        };
        if (numInputs.count(inputName)) return Ctx::Num;
        if (inputName == "VALUE") {
            if (opcode == "looks_seteffectto" || opcode == "looks_changeeffectby" ||
                opcode == "sound_seteffectto" || opcode == "sound_changeeffectby" ||
                opcode == "data_changevariableby" || opcode == "pen_setPenColorParamTo" ||
                opcode == "pen_changePenColorParamBy") {
                return Ctx::Num;
            }
            return Ctx::Generic;
        }
        if (inputName == "NUM" || inputName == "NUM1" || inputName == "NUM2") return Ctx::Num;
        if (inputName == "OPERAND" && opcode == "operator_not") return Ctx::Bool;
        if (opcode == "sensing_touchingobject" && inputName == "TOUCHINGOBJECTMENU")
            return Ctx::Touchable;
        if (opcode == "operator_contains") return Ctx::Str;
        return Ctx::Generic;
    }

    LBNode convertInput(const Target& t, const Block& parent, const std::string& inputName,
                        const Input& in) const {
        Ctx ctx = inputContext(parent.opcode, inputName);
        if (ctx == Ctx::Key) return convertKeyInput(t, parent, in);
        if (ctx == Ctx::Position) return convertPositionInput(t, parent, inputName, in);
        if (ctx == Ctx::Touchable) return convertTouchableInput(t, parent, in);
        if (ctx == Ctx::Color) return convertColorInput(t, parent, in);
        if (ctx == Ctx::Sound) return convertMenuElementChoice(t, parent.opcode, inputName, in);
        if (ctx == Ctx::CloneChoice) {
            if (!in.blockId.empty()) {
                const Block* menu = t.getBlock(in.blockId);
                if (menu && menu->shadow) {
                    std::string val = fieldValue(*menu, "CLONE_OPTION");
                    if (val.empty() && !menu->fields.empty()) val = menu->fields.begin()->second.value;
                    if (val == "_myself_") {
                        LBNode n;
                        n.kind = "Myself";
                        n.emitSelf = false;
                        return n;
                    }
                    LBNode n;
                    n.kind = "WithCloneExpr";
                    n.children.push_back(makeStrId(val));
                    n.walk = n.children;
                    n.emitSelf = false;
                    return n;
                }
                if (const Block* expr = t.getBlock(in.blockId)) {
                    LBNode n;
                    n.kind = "WithCloneExpr";
                    n.children.push_back(convertExprBlock(t, *expr, Ctx::Generic));
                    n.walk = n.children;
                    n.emitSelf = false;
                    return n;
                }
            }
            LBNode n;
            n.kind = "WithCloneExpr";
            n.value = "empty";
            n.emitSelf = false;
            return n;
        }

        if (in.isLiteral) {
            if (in.literalType == 12 || in.literalType == 13) {
                LBNode data = (in.literalType == 12)
                    ? makeQualifiedVar(t, in.literalId, in.literalValue)
                    : makeQualifiedList(t, in.literalId, in.literalValue);
                if (ctx == Ctx::Num) return asWrapper("AsNumber", data);
                if (ctx == Ctx::Str) return asWrapper("AsString", data);
                if (ctx == Ctx::Bool) return asWrapper("AsBool", data);
                return data;
            }
            if (ctx == Ctx::Str) {
                LBNode str = convertLiteralAsString(in);
                if (!str.kind.empty()) return str;
                if (in.literalType == 10) return makeString(in.literalValue);
                // e.g. numeric literal in string slot -> AsString(NumberLiteral)
                return asWrapper("AsString", convertLiteralAsNumber(in));
            }
            if (ctx == Ctx::Num) {
                return convertLiteralAsNumber(in);
            }
            if (ctx == Ctx::Bool) {
                return convertLiteralAsBool(in);
            }
            if (ctx == Ctx::Comparable) {
                // Num first, then String.
                if (in.literalType == 4 || in.literalType == 5 || in.literalType == 6 ||
                    in.literalType == 7 || in.literalType == 8) {
                    return convertLiteralAsNumber(in);
                }
                if (in.literalType == 10) {
                    if (isNumberLike(in.literalValue)) return convertLiteralAsNumber(in);
                    return makeString(in.literalValue);
                }
                return convertLiteralAsNumber(in);
            }
            // Generic: Num -> String -> Bool -> Data.
            if (in.literalType == 4 || in.literalType == 5 || in.literalType == 6 ||
                in.literalType == 7 || in.literalType == 8) {
                return convertLiteralAsNumber(in);
            }
            if (in.literalType == 10) {
                if (isNumberLike(in.literalValue)) return convertLiteralAsNumber(in);
                return makeString(in.literalValue);
            }
            if (in.literalType == 9) {
                // color literal only in color context; generic treat as string (as parser does for
                // string positions) or unspecified.
                return makeString(in.literalValue);
            }
            if (in.literalType == 11) {
                return makeString(in.literalValue);
            }
            if (in.literalType == 12) return makeQualifiedVar(t, in.literalId, in.literalValue);
            if (in.literalType == 13) return makeQualifiedList(t, in.literalId, in.literalValue);
            LBNode n = makeTokenLeaf("UnspecifiedExpression", "");
            return n;
        }
        if (in.blockId.empty()) {
            LBNode n;
            if (ctx == Ctx::Bool) return makeTokenLeaf("UnspecifiedBoolExpr", "");
            return makeTokenLeaf("UnspecifiedExpression", "");
        }
        const Block* block = t.getBlock(in.blockId);
        if (!block) return makeTokenLeaf("UnspecifiedExpression", "");
        LBNode inner = convertExprBlock(t, *block, ctx);
        if (ctx == Ctx::Num) {
            // If the referenced block is not a numeric expression, convertNumExpr wraps it in AsNumber.
            std::string no = normalizeOpcode(block->opcode);
            if (!numExprOpcodes().count(no) && no != "argument_reporter_string_number" &&
                no != "argument_reporter_boolean") {
                return asWrapper("AsNumber", inner);
            }
        } else if (ctx == Ctx::Str) {
            std::string no = normalizeOpcode(block->opcode);
            if (!stringExprOpcodes().count(no) && no != "argument_reporter_string_number" &&
                no != "argument_reporter_boolean") {
                return asWrapper("AsString", inner);
            }
        } else if (ctx == Ctx::Bool) {
            std::string no = normalizeOpcode(block->opcode);
            if (!boolExprOpcodes().count(no) && no != "argument_reporter_boolean") {
                return asWrapper("AsBool", inner);
            }
        } else if (ctx == Ctx::Comparable) {
            std::string no = normalizeOpcode(block->opcode);
            bool ok = numExprOpcodes().count(no) || stringExprOpcodes().count(no) ||
                      no == "argument_reporter_string_number" ||
                      no == "argument_reporter_boolean";
            if (!ok) {
                return asWrapper("AsNumber", inner);
            }
        } else if (ctx == Ctx::Generic) {
            // Generic: Numeric predicates are evaluated before String/Bool; convertExprBlock
            // already selected based on opcode.
            std::string no = normalizeOpcode(block->opcode);
            if (!numExprOpcodes().count(no) && !stringExprOpcodes().count(no) &&
                !boolExprOpcodes().count(no) && no != "argument_reporter_string_number" &&
                no != "argument_reporter_boolean") {
                // Data expressions / unknown; convertExprBlock below handles literals & fallback.
            }
        }
        return inner;
    }

    LBNode convertExprBlock(const Target& t, const Block& b, Ctx) const {
        if (b.shadow) {
            // Shadow expression blocks are not normally referenced as expression blocks except
            // parameter prototypes; treat as unspecified/parameter.
            if (b.opcode == "argument_reporter_string_number" ||
                b.opcode == "argument_reporter_boolean") {
                return makeParameter(fieldValue(b, "VALUE"));
            }
        }
        std::string op = normalizeOpcode(b.opcode);
        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
            return makeParameter(fieldValue(b, "VALUE"));
        }
        if (op == "sensing_answer") {
            return makeTokenLeaf("Answer", "");
        }
        if (op == "operator_round") {
            LBNode n;
            n.kind = "Expr";
            n.value = "operator_round";
            n.emitSelf = true;
            n.children.push_back(convertInput(t, b, "NUM", inputOrEmpty(b, "NUM")));
            n.walk = n.children;
            return n;
        }
        if (op == "operator_not") {
            LBNode n;
            n.kind = "Expr";
            n.value = "operator_not";
            n.emitSelf = true;
            n.children.push_back(convertInput(t, b, "OPERAND", inputOrEmpty(b, "OPERAND")));
            n.walk = n.children;
            return n;
        }
        if (op == "operator_mathop") {
            std::string fn = fieldValue(b, "OPERATOR");
            LBNode func = makeTokenLeaf("NumFunct", fn);
            LBNode child = convertInput(t, b, "NUM", inputOrEmpty(b, "NUM"));
            LBNode n = wrapExprNode("Expr", "operator_mathop", {func, child});
            return n;
        }
        if (op == "operator_add" || op == "operator_subtract" || op == "operator_multiply" ||
            op == "operator_divide" || op == "operator_mod" || op == "operator_random" ||
            op == "operator_gt" || op == "operator_lt" || op == "operator_equals" ||
            op == "operator_and" || op == "operator_or" || op == "operator_contains") {
            std::string in1 = "NUM1", in2 = "NUM2";
            if (op == "operator_random") { in1 = "FROM"; in2 = "TO"; }
            else if (op == "operator_gt" || op == "operator_lt" || op == "operator_equals") {
                in1 = "OPERAND1"; in2 = "OPERAND2";
            } else if (op == "operator_and" || op == "operator_or") {
                in1 = "OPERAND1"; in2 = "OPERAND2";
            } else if (op == "operator_contains") {
                in1 = "STRING1"; in2 = "STRING2";
            }
            LBNode a = convertInput(t, b, in1, inputOrEmpty(b, in1));
            LBNode c = convertInput(t, b, in2, inputOrEmpty(b, in2));
            return wrapExprNode("Expr", op, {std::move(a), std::move(c)});
        }
        if (op == "operator_join") {
            LBNode a = convertInput(t, b, "STRING1", inputOrEmpty(b, "STRING1"));
            LBNode c = convertInput(t, b, "STRING2", inputOrEmpty(b, "STRING2"));
            return wrapExprNode("Expr", op, {std::move(a), std::move(c)});
        }
        if (op == "operator_letter_of") {
            LBNode a = convertInput(t, b, "LETTER", inputOrEmpty(b, "LETTER"));
            LBNode c = convertInput(t, b, "STRING", inputOrEmpty(b, "STRING"));
            return wrapExprNode("Expr", op, {std::move(a), std::move(c)});
        }
        if (op == "operator_length") {
            LBNode a = convertInput(t, b, "STRING", inputOrEmpty(b, "STRING"));
            return wrapExprNode("Expr", op, {std::move(a)});
        }
        if (op == "sensing_keypressed") {
            LBNode key = convertKeyInput(t, b, inputOrEmpty(b, "KEY_OPTION"));
            return wrapExprNode("Expr", op, {std::move(key)});
        }
        if (op == "sensing_mousedown" || op == "sensing_mousex" || op == "sensing_mousey" ||
            op == "sensing_loudness" || op == "sensing_timer" ||
            op == "sensing_dayssince2000" || op == "sensing_username" ||
            op == "motion_xposition" || op == "motion_yposition" || op == "motion_direction" ||
            op == "looks_size" || op == "sound_volume" || op == "music_getTempo" ||
            op == "translate_getViewerLanguage" || op == "videoSensing_videoOn" ||
            op == "videoSensing_whenMotionGreaterThan" || op == "sensing_setdragmode" ||
            op == "looks_costumenumbername" || op == "looks_backdropnumbername") {
            std::string cls = op;
            if (op == "looks_costumenumbername") {
                LBNode n;
                n.kind = "Expr";
                n.value = "looks_costumenumbername:" + fieldValue(b, "NUMBER_NAME");
                n.children.push_back(makeTokenLeaf("NameNum", fieldValue(b, "NUMBER_NAME")));
                n.walk = n.children;
                n.emitSelf = true;
                return n;
            }
            if (op == "looks_backdropnumbername") {
                LBNode n;
                n.kind = "Expr";
                n.value = "looks_backdropnumbername:" + fieldValue(b, "NUMBER_NAME");
                n.children.push_back(makeTokenLeaf("NameNum", fieldValue(b, "NUMBER_NAME")));
                n.walk = n.children;
                n.emitSelf = true;
                return n;
            }
            if (op == "sensing_current") {
                LBNode n;
                n.kind = "Expr";
                n.value = "sensing_current";
                n.emitSelf = true;
                n.children.push_back(makeTokenLeaf("TimeComp", fieldValue(b, "CURRENTMENU")));
                n.walk = n.children;
                return n;
            }
            return makeTokenLeaf("Expr", cls);
        }
        if (op == "sensing_touchingobject") {
            LBNode touch = convertTouchableInput(t, b, inputOrEmpty(b, "TOUCHINGOBJECTMENU"));
            return wrapExprNode("Expr", op, {std::move(touch)});
        }
        if (op == "sensing_touchingcolor" || op == "sensing_coloristouchingcolor") {
            LBNode a = convertColorInput(t, b, inputOrEmpty(b, "COLOR"));
            if (op == "sensing_coloristouchingcolor") {
                LBNode c = convertColorInput(t, b, inputOrEmpty(b, "COLOR2"));
                return wrapExprNode("Expr", op, {std::move(a), std::move(c)});
            }
            return wrapExprNode("Expr", op, {std::move(a)});
        }
        if (op == "sensing_distanceto") {
            LBNode pos = convertPositionInput(t, b, "DISTANCETOMENU", inputOrEmpty(b, "DISTANCETOMENU"));
            return wrapExprNode("Expr", op, {std::move(pos)});
        }
        if (op == "sensing_of") {
            std::string prop = fieldValue(b, "PROPERTY");
            LBNode attr;
            if (isFixedAttributeName(prop)) attr = makeTokenLeaf("FixedAttribute", prop);
            else attr = makeVariableProperty(prop);
            LBNode elem = makeTokenLeaf("ElementChoice", "MenuOrExpr:" + prop);
            // sensing_of object choice
            if (auto* objin = getInput(b, "OBJECT")) {
                elem = convertElementChoiceForSensing(t, b, *objin);
            }
            LBNode n;
            n.kind = "Expr";
            n.value = "sensing_of";
            n.emitSelf = true;
            n.children.push_back(attr);
            n.children.push_back(elem);
            n.walk = n.children;
            return n;
        }
        if (op == "data_itemoflist") {
            LBNode list = makeQualifiedList(t, fieldId(b, "LIST"), fieldValue(b, "LIST"));
            LBNode idx = convertInput(t, b, "INDEX", inputOrEmpty(b, "INDEX"));
            return wrapExprNode("Expr", op, {std::move(list), std::move(idx)});
        }
        if (op == "data_itemnumoflist") {
            LBNode list = makeQualifiedList(t, fieldId(b, "LIST"), fieldValue(b, "LIST"));
            LBNode item = convertInput(t, b, "ITEM", inputOrEmpty(b, "ITEM"));
            return wrapExprNode("Expr", op, {std::move(list), std::move(item)});
        }
        if (op == "data_lengthoflist") {
            LBNode list = makeQualifiedList(t, fieldId(b, "LIST"), fieldValue(b, "LIST"));
            return wrapExprNode("Expr", op, {std::move(list)});
        }
        if (op == "data_listcontainsitem") {
            LBNode list = makeQualifiedList(t, fieldId(b, "LIST"), fieldValue(b, "LIST"));
            LBNode item = convertInput(t, b, "ITEM", inputOrEmpty(b, "ITEM"));
            return wrapExprNode("Expr", op, {std::move(list), std::move(item)});
        }
        if (op == "translate_getTranslate") {
            LBNode words = convertInput(t, b, "WORDS", inputOrEmpty(b, "WORDS"));
            LBNode lang;
            auto it = b.inputs.find("LANGUAGE");
            if (it != b.inputs.end() && !it->second.blockId.empty()) {
                const Block* menu = t.getBlock(it->second.blockId);
                if (menu && menu->shadow) {
                    std::string langName = fieldValue(*menu, "languages");
                    if (langName.empty() && !menu->fields.empty())
                        langName = menu->fields.begin()->second.value;
                    lang = makeTokenLeaf("TFixedLanguage", langName);
                } else if (const Block* expr = t.getBlock(it->second.blockId)) {
                    LBNode child = convertExprBlock(t, *expr, Ctx::Generic);
                    lang.kind = "TExprLanguage";
                    lang.children.push_back(std::move(child));
                    lang.walk = lang.children;
                    lang.emitSelf = false;
                }
            } else {
                lang = makeTokenLeaf("TFixedLanguage", "");
            }
            return wrapExprNode("Expr", op, {std::move(words), std::move(lang)});
        }
        if (op == "operator_add" || op == "operator_subtract") {}
        // Generic expression dynamic dispatch by input types.
        // Determine whether this opcode was recognized as a specific expression; otherwise
        // build a generic node with all inputs converted generically.
        std::vector<LBNode> children;
        for (const auto& [key, in] : b.inputs) {
            if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
            if (key == "COSTUME" || key == "BACKDROP" || key == "SOUND_MENU" ||
                key == "TOUCHINGOBJECTMENU" || key == "DISTANCETOMENU" || key == "TO" ||
                key == "TOWARDS")
                continue;
            children.push_back(convertInput(t, b, key, in));
        }
        return wrapExprNode("Expr", op, std::move(children));
    }

    LBNode convertElementChoiceForSensing(const Target& t, const Block&,
                                          const Input& in) const {
        if (!in.blockId.empty()) {
            const Block* menu = t.getBlock(in.blockId);
            if (menu && menu->shadow) {
                std::string val = fieldValue(*menu, "OBJECT");
                if (val.empty() && !menu->fields.empty()) val = menu->fields.begin()->second.value;
                LBNode n;
                n.kind = "ElementChoice";
                n.value = "WithExpr:StrId:" + val;
                n.emitSelf = true;
                return n;
            }
            const Block* expr = t.getBlock(in.blockId);
            if (expr) {
                LBNode child = convertExprBlock(t, *expr, Ctx::Generic);
                LBNode n;
                n.kind = "ElementChoice";
                n.value = "WithExpr:" + lbKey(child);
                n.emitSelf = true;
                return n;
            }
        }
        LBNode n;
        n.kind = "ElementChoice";
        n.value = "WithExpr:empty";
        n.emitSelf = true;
        return n;
    }

    const Input& inputOrEmpty(const Block& b, const std::string& name) const {
        static const Input empty;
        auto it = b.inputs.find(name);
        return it == b.inputs.end() ? empty : it->second;
    }

    std::string fieldId(const Block& b, const std::string& name) const {
        return getFieldId(b, name);
    }

    void collectStringLiterals(const Target& t, const Block& b,
                               std::vector<std::string>& out) const {
        for (const auto& [k, in] : b.inputs) {
            if (in.isLiteral && (in.literalType == 10 || in.literalType == 11)) {
                out.push_back(in.literalValue);
            } else if (!in.blockId.empty()) {
                if (const Block* c = t.getBlock(in.blockId)) collectStringLiterals(t, *c, out);
            }
        }
    }

    LBNode buildStatementNode(const Target& t, const Block& b) {
        std::string op = normalizeOpcode(b.opcode);
        LBNode n;
        n.kind = "Stmt";
        n.value = op;
        n.emitSelf = true;

        auto walkStmtList = [&](const std::string& start) {
            LBNode listNode;
            listNode.kind = "StmtList";
            listNode.emitSelf = false;
            std::string id = start;
            std::unordered_set<std::string> visited;
            while (!id.empty() && visited.insert(id).second) {
                const Block* sb = t.getBlock(id);
                if (!sb || sb->shadow || isMenuOpcode(sb->opcode)) break;
                listNode.children.push_back(buildStatementNode(t, *sb));
                id = sb->next;
            }
            listNode.walk = listNode.children;
            return listNode;
        };

        if (op == "control_stop") {
            std::string opt = fieldValue(b, "STOP_OPTION");
            n.value = "control_stop:" + opt;
            if (opt == "other scripts in sprite" || opt == "other scripts in stage") {
                n.value = "StopOtherScriptsInSprite";
            } else if (opt == "this script") {
                n.value = "StopThisScript";
            } else {
                n.value = "StopAll";
            }
        } else if (op == "procedures_call") {
            // CallStmt: token key includes procedure ident and expressions; TokenVisitor only
            // traverses argument expressions.
            n.value = "procedures_call";
            LBNode ident = makeStrId(b.mutation.proccode);
            n.children.push_back(ident);
            LBNode exprList;
            exprList.kind = "ExpressionList";
            exprList.emitSelf = false;
            // Arguments are keyed by argumentIds order.
            const auto& ids = b.mutation.argumentIds;
            for (const auto& argId : ids) {
                auto it = b.inputs.find(argId);
                if (it == b.inputs.end()) {
                    exprList.children.push_back(makeTokenLeaf("UnspecifiedBoolExpr", ""));
                } else {
                    exprList.children.push_back(convertInput(t, b, argId, it->second));
                }
            }
            if (ids.empty()) {
                for (const auto& [k, in] : b.inputs) {
                    exprList.children.push_back(convertInput(t, b, k, in));
                }
            }
            exprList.walk = exprList.children;
            n.children.push_back(exprList);
            n.walk.push_back(exprList);
            return n;
        } else if (op == "procedures_definition") {
            // handled at procedure level
        } else if (op == "data_setvariableto" || op == "data_changevariableby") {
            std::string fname = "VALUE";
            auto it = b.inputs.find(fname);
            LBNode value = it == b.inputs.end() ? makeTokenLeaf("UnspecifiedExpression", "")
                                                  : convertInput(t, b, fname, it->second);
            LBNode ident = makeQualifiedVar(t, fieldId(b, "VARIABLE"), fieldValue(b, "VARIABLE"));
            n.children.push_back(ident);
            n.children.push_back(value);
            n.walk = n.children;
            return n;
        } else if (op == "data_showvariable" || op == "data_hidevariable") {
            LBNode ident = makeQualifiedVar(t, fieldId(b, "VARIABLE"), fieldValue(b, "VARIABLE"));
            n.children.push_back(ident);
            n.walk = n.children;
            return n;
        } else if (isListBlock(op)) {
            LBNode ident = makeQualifiedList(t, fieldId(b, "LIST"), fieldValue(b, "LIST"));
            n.children.push_back(ident);
            std::vector<const char*> inputOrder;
            if (op == "data_addtolist") inputOrder = {"ITEM"};
            else if (op == "data_deleteoflist") inputOrder = {"INDEX"};
            else if (op == "data_deletealloflist") inputOrder = {};
            else if (op == "data_insertatlist" || op == "data_replaceitemoflist")
                inputOrder = {"ITEM", "INDEX"};
            else if (op == "data_itemoflist") inputOrder = {"INDEX"};
            else if (op == "data_itemnumoflist") inputOrder = {"ITEM"};
            else if (op == "data_lengthoflist") inputOrder = {};
            else if (op == "data_listcontainsitem") inputOrder = {"ITEM"};
            else if (op == "data_showlist" || op == "data_hidelist") inputOrder = {};
            for (const char* key : inputOrder) {
                if (auto* in = getInput(b, key)) {
                    n.children.push_back(convertInput(t, b, key, *in));
                } else {
                    n.children.push_back(makeTokenLeaf("UnspecifiedExpression", ""));
                }
            }
            if (op == "data_itemoflist" || op == "data_itemnumoflist") {
                // StringExpr return conversion: List index numeric; item generic
            }
            n.walk = n.children;
            return n;
        } else if (op == "control_if" || op == "control_if_else") {
            if (auto* cin = getInput(b, "CONDITION"))
                n.children.push_back(convertInput(t, b, "CONDITION", *cin));
            else
                n.children.push_back(makeTokenLeaf("UnspecifiedBoolExpr", ""));
            auto* s1 = getInput(b, "SUBSTACK");
            LBNode l1 = s1 ? walkStmtList(s1->blockId) : LBNode{};
            if (l1.kind.empty()) { l1.kind = "StmtList"; l1.emitSelf = false; }
            n.children.push_back(l1);
            if (op == "control_if_else") {
                auto* s2 = getInput(b, "SUBSTACK2");
                LBNode l2 = s2 ? walkStmtList(s2->blockId) : LBNode{};
                if (l2.kind.empty()) { l2.kind = "StmtList"; l2.emitSelf = false; }
                n.children.push_back(l2);
            }
            n.walk = n.children;
            return n;
        } else if (op == "control_repeat") {
            if (auto* tin = getInput(b, "TIMES"))
                n.children.push_back(convertInput(t, b, "TIMES", *tin));
            else
                n.children.push_back(makeTokenLeaf("UnspecifiedNumExpr", ""));
            auto* s1 = getInput(b, "SUBSTACK");
            LBNode l1 = s1 ? walkStmtList(s1->blockId) : LBNode{};
            if (l1.kind.empty()) { l1.kind = "StmtList"; l1.emitSelf = false; }
            n.children.push_back(l1);
            n.walk = n.children;
            return n;
        } else if (op == "control_repeat_until" || op == "control_wait_until") {
            if (auto* cin = getInput(b, "CONDITION"))
                n.children.push_back(convertInput(t, b, "CONDITION", *cin));
            else
                n.children.push_back(makeTokenLeaf("UnspecifiedBoolExpr", ""));
            if (op == "control_repeat_until") {
                auto* s1 = getInput(b, "SUBSTACK");
                LBNode l1 = s1 ? walkStmtList(s1->blockId) : LBNode{};
                if (l1.kind.empty()) { l1.kind = "StmtList"; l1.emitSelf = false; }
                n.children.push_back(l1);
            }
            n.walk = n.children;
            return n;
        } else if (op == "control_forever") {
            auto* s1 = getInput(b, "SUBSTACK");
            LBNode l1 = s1 ? walkStmtList(s1->blockId) : LBNode{};
            if (l1.kind.empty()) { l1.kind = "StmtList"; l1.emitSelf = false; }
            n.children.push_back(l1);
            n.walk = n.children;
            return n;
        } else if (op == "control_wait") {
            if (auto* in = getInput(b, "DURATION"))
                n.children.push_back(convertInput(t, b, "DURATION", *in));
            n.walk = n.children;
            return n;
        } else if (op == "event_broadcast" || op == "event_broadcastandwait") {
            if (auto* bin = getInput(b, "BROADCAST_INPUT")) {
                LBNode msgExpr = convertInput(t, b, "BROADCAST_INPUT", *bin);
                LBNode msg;
                msg.kind = "Message";
                msg.emitSelf = false;
                msg.children.push_back(std::move(msgExpr));
                msg.walk = msg.children;
                n.children.push_back(std::move(msg));
            }
            n.walk = n.children;
            return n;
        } else if (op == "control_create_clone_of") {
            if (auto* cin = getInput(b, "CLONE_OPTION"))
                n.children.push_back(convertInput(t, b, "CLONE_OPTION", *cin));
            n.walk = n.children;
            return n;
        } else if (op == "operator_" && false) {
        } else if (op == "looks_switchcostumeto") {
            if (auto* cin = getInput(b, "COSTUME"))
                n.children.push_back(convertMenuElementChoice(t, op, "COSTUME", *cin));
            n.walk = n.children;
            return n;
        } else if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait") {
            if (auto* bin = getInput(b, "BACKDROP"))
                n.children.push_back(convertMenuElementChoice(t, op, "BACKDROP", *bin));
            n.walk = n.children;
            return n;
        } else if (op == "sound_play" || op == "sound_playuntildone") {
            if (auto* sin = getInput(b, "SOUND_MENU"))
                n.children.push_back(convertMenuElementChoice(t, op, "SOUND_MENU", *sin));
            n.walk = n.children;
            return n;
        } else if (op == "motion_goto" || op == "motion_glideto" || op == "motion_pointtowards") {
            std::string inName = (op == "motion_pointtowards") ? "TOWARDS" : "TO";
            if (op == "motion_glideto") {
                if (auto* in = getInput(b, "SECS"))
                    n.children.push_back(convertInput(t, b, "SECS", *in));
            }
            if (auto* in = getInput(b, inName))
                n.children.push_back(convertInput(t, b, inName, *in));
            n.walk = n.children;
            return n;
        } else if (op == "motion_glidesecstoxy") {
            if (auto* in = getInput(b, "SECS")) n.children.push_back(convertInput(t, b, "SECS", *in));
            if (auto* in = getInput(b, "X")) n.children.push_back(convertInput(t, b, "X", *in));
            if (auto* in = getInput(b, "Y")) n.children.push_back(convertInput(t, b, "Y", *in));
            n.walk = n.children;
            return n;
        } else if (op == "looks_say" || op == "looks_think" || op == "looks_sayforsecs" ||
                   op == "looks_thinkforsecs") {
            if (auto* in = getInput(b, "MESSAGE"))
                n.children.push_back(convertInput(t, b, "MESSAGE", *in));
            if (op == "looks_sayforsecs" || op == "looks_thinkforsecs") {
                if (auto* in = getInput(b, "SECS"))
                    n.children.push_back(convertInput(t, b, "SECS", *in));
            }
            n.walk = n.children;
            return n;
        } else if (op == "sensing_askandwait") {
            if (auto* in = getInput(b, "QUESTION"))
                n.children.push_back(convertInput(t, b, "QUESTION", *in));
            n.walk = n.children;
            return n;
        } else if (op == "sensing_touchingobject") {
            if (auto* in = getInput(b, "TOUCHINGOBJECTMENU"))
                n.children.push_back(convertInput(t, b, "TOUCHINGOBJECTMENU", *in));
            n.walk = n.children;
            return n;
        } else if (op == "data_showvariable" || op == "data_hidevariable") {
            // handled above
        } else {
            // Generic statement: convert every non-substack input with its context, plus nested
            // substack blocks if any.
            for (const auto& [key, in] : b.inputs) {
                if (key == "SUBSTACK" || key == "SUBSTACK2") continue;
                n.children.push_back(convertInput(t, b, key, in));
            }
            if (auto* s1 = getInput(b, "SUBSTACK")) {
                LBNode l1 = walkStmtList(s1->blockId);
                l1.kind = "StmtList";
                l1.emitSelf = false;
                n.children.push_back(std::move(l1));
            }
            if (auto* s2 = getInput(b, "SUBSTACK2")) {
                LBNode l2 = walkStmtList(s2->blockId);
                l2.kind = "StmtList";
                l2.emitSelf = false;
                n.children.push_back(std::move(l2));
            }
            n.walk = n.children;
            // Fix fields used by special statement classes (stop option handled above).
            return n;
        }
        return n;
    }

    LBNode buildEventNode(const Target& t, const Block& b) {
        std::string op = normalizeOpcode(b.opcode);
        LBNode n;
        n.kind = "Event";
        n.value = op;
        n.emitSelf = true;
        if (op == "event_whenbroadcastreceived") {
            std::string name = fieldValue(b, "BROADCAST_OPTION");
            n.children.push_back(makeString(name));
        } else if (op == "event_whenkeypressed") {
            LBNode key = convertKeyInput(t, b, inputOrEmpty(b, "KEY_OPTION"));
            n.children.push_back(std::move(key));
        } else if (op == "event_whengreaterthan") {
            std::string attr = fieldValue(b, "WHENGREATERTHANMENU");
            LBNode attrNode = makeTokenLeaf("EventAttribute", attr);
            LBNode val = convertInput(t, b, "VALUE", inputOrEmpty(b, "VALUE"));
            n.children.push_back(std::move(attrNode));
            n.children.push_back(std::move(val));
        } else if (op == "event_whenbackdropswitchesto") {
            n.children.push_back(makeStrId(fieldValue(b, "BACKDROP")));
        } else if (op == "when_volume_over") {
            LBNode attrNode = makeTokenLeaf("EventAttribute", fieldValue(b, "MENU_LIST"));
            LBNode val = convertInput(t, b, "SOUNDVOLUME", inputOrEmpty(b, "SOUNDVOLUME"));
            n.children.push_back(std::move(attrNode));
            n.children.push_back(std::move(val));
        } else if (op == "when_brightness_less") {
            LBNode val = convertInput(t, b, "BRIGHTNESS", inputOrEmpty(b, "BRIGHTNESS"));
            n.children.push_back(std::move(val));
        } else if (op == "videoSensing_whenMotionGreaterThan") {
            LBNode val = convertInput(t, b, "REFERENCE", inputOrEmpty(b, "REFERENCE"));
            n.children.push_back(std::move(val));
        }
        n.walk = n.children;
        return n;
    }

    void emitStmtList(const Target& t, const std::string& start) {
        std::string id = start;
        std::unordered_set<std::string> visited;
        while (!id.empty() && visited.insert(id).second) {
            const Block* b = t.getBlock(id);
            if (!b || b->shadow || isMenuOpcode(b->opcode)) break;
            LBNode stmt = buildStatementNode(t, *b);
            add(stmt);
            id = b->next;
        }
    }

    void emitScriptWithEvent(const Target& t, const Block& b) {
        LBNode ev = buildEventNode(t, b);
        add(ev);
        emitStmtList(t, b.next);
    }

    void emitNeverScript(const Target& t, const Block& b) {
        if (isExpressionOpcode(b.opcode)) {
            LBNode inner = convertExprBlock(t, b, Ctx::Generic);
            LBNode stmt;
            stmt.kind = "ExpressionStmt";
            stmt.emitSelf = true;
            stmt.children.push_back(inner);
            stmt.walk = stmt.children;
            add(stmt);
        } else {
            emitStmtList(t, b.id);
        }
    }

    void emitProcedure(const Target& t, const Block& def) {
        // Build ProcedureDefinition node: token key includes procedure ident, parameters and
        // body; token traversal emits parameter identifier tokens + body statement tokens.
        const ProcedureInfo* pi = nullptr;
        for (const auto& proc : t.procedures) {
            if (proc.defBlockId == def.id) { pi = &proc; break; }
        }
        LBNode procNode;
        procNode.kind = "ProcedureDefinition";
        procNode.value = pi ? pi->proccode : "";
        procNode.emitSelf = true;

        // Identifier is part of equality but not traversed by TokenVisitor.
        LBNode ident = makeStrId(def.id);
        procNode.children.push_back(ident);

        LBNode paramsNode;
        paramsNode.kind = "ParameterDefinitionList";
        paramsNode.emitSelf = false;
        if (pi) {
            for (const auto& name : pi->argNames) {
                LBNode pd;
                pd.kind = "ParameterDefinition";
                pd.emitSelf = false;
                LBNode pid = makeStrId(name);
                pd.children.push_back(pid);
                pd.walk.push_back(pid);
                paramsNode.children.push_back(std::move(pd));
                paramsNode.walk.push_back(paramsNode.children.back());
            }
        }
        // Rebuild walk because of move ordering above.
        paramsNode.walk = paramsNode.children;
        procNode.children.push_back(paramsNode);
        procNode.walk.push_back(paramsNode);

        LBNode body;
        body.kind = "StmtList";
        body.emitSelf = false;
        std::string id = def.next;
        std::unordered_set<std::string> visited;
        while (!id.empty() && visited.insert(id).second) {
            const Block* sb = t.getBlock(id);
            if (!sb || sb->shadow || isMenuOpcode(sb->opcode)) break;
            body.children.push_back(buildStatementNode(t, *sb));
            id = sb->next;
        }
        body.walk = body.children;
        procNode.children.push_back(body);
        procNode.walk.push_back(body);

        add(procNode);
    }
};

double metricTokenEntropy(const Program& p) {
    Tokenizer tz(p);
    return tz.calculate();
}

// ---------------------------------------------------------------------------
// Slice metrics (CFG / PDG / SliceProfile)
// ---------------------------------------------------------------------------

std::string normalizeProccode(const std::string& code) {
    std::string out = code;
    size_t pos = 0;
    while ((pos = out.find("%n", pos)) != std::string::npos) {
        out.replace(pos, 2, "%s");
        pos += 2;
    }
    return out;
}

enum class SliceNodeKind {
    Entry, Exit, Stmt, Event, AttrEvent, Message, CloneEvent, Procedure, CallReturn
};

struct SliceNode {
    int id = 0;
    SliceNodeKind kind = SliceNodeKind::Entry;
    const Target* actor = nullptr;
    const Block* block = nullptr;
    bool looseExpr = false;
    std::string procKey;
    std::string procScopeId;
    const ProcedureInfo* procInfo = nullptr;
    std::string messageName;
    std::string cloneName;
    int stmtKeyId = -1;
    std::vector<int> defs;
    std::vector<int> uses;

    bool astIsStmt() const {
        return kind == SliceNodeKind::Stmt || kind == SliceNodeKind::CallReturn;
    }
};

class SliceAnalyzer {
public:
    explicit SliceAnalyzer(const Program& program)
        : p(program), resolver{program} {
        buildCFG();
        buildPDG();
        computeSlices();
    }

    double coverage() const {
        if (profileCount_ == 0) return 0.0;
        if (scriptLength_ == 0) return 0.0;
        double sum = 0.0;
        for (size_t sz : sliceSizes_) {
            sum += static_cast<double>(sz) / static_cast<double>(scriptLength_);
        }
        return sum / static_cast<double>(profileCount_);
    }

    double overlap() const {
        if (profileCount_ == 0) return 0.0;
        double sum = 0.0;
        for (size_t sz : sliceSizes_) {
            if (sz != 0) {
                sum += static_cast<double>(intersectionSize_) / static_cast<double>(sz);
            }
        }
        return sum / static_cast<double>(profileCount_);
    }

    double tightness() const {
        if (scriptLength_ == 0) return 0.0;
        return static_cast<double>(intersectionSize_) / static_cast<double>(scriptLength_);
    }

private:
    const Program& p;
    VarResolver resolver;

    std::vector<SliceNode> nodes;
    std::vector<std::vector<int>> succ;
    std::vector<std::vector<int>> pred;
    std::set<int> current;
    std::map<std::string, int> procNodes;
    std::map<std::string, int> messageNodes;
    std::map<std::string, int> cloneNodes;
    std::map<int, std::set<int>> procEnds;
    std::vector<std::pair<int, int>> callReturnProc; // returnNode -> procNode
    std::vector<int> expressionBroadcasts;
    std::vector<int> receivedMessages;

    // PDG graph over CFG node ids
    std::vector<std::vector<int>> pdgSucc;
    std::vector<std::vector<int>> pdgPred;

    // Interned defineable/use keys.
    mutable std::unordered_map<std::string, int> keyIdOf_;
    mutable std::vector<std::string> keyText_;

    // Interned canonical statement keys (only equality matters for slicing).
    std::unordered_map<std::string, int> stmtKeyToId_;
    int stmtKeyCount_ = 0;

    // Statement identity mapping.
    std::vector<int> nodeStmtId_;
    std::vector<int> stmtFirstNode_;
    int scriptLength_ = 0;

    // SliceProfile summary.
    int profileCount_ = 0;
    std::vector<size_t> sliceSizes_;
    size_t intersectionSize_ = 0;

    // Post-dominator tree queries.
    std::vector<int> postDomParent;
    std::vector<int> postDomTin;
    std::vector<int> postDomTout;
    std::vector<int> postDomDepth;
    std::vector<std::vector<int>> postDomUp;

    struct ParamUseCacheEntry {
        std::string scope;
        std::vector<int> keys;
    };
    mutable std::unordered_map<const Block*, ParamUseCacheEntry> paramStmtCache_;
    mutable std::unordered_set<const Block*> noParamStmtCache_;
    mutable std::unordered_map<const Block*, std::string> canonStmtCache_;

    // Statement reachability over the PDG (condensation DAG bitsets).
    std::vector<int> nodeComp_;
    std::vector<uint64_t> reachBack_;
    std::vector<uint64_t> reachFwd_;

    int internKey(const std::string& key) const {
        auto it = keyIdOf_.find(key);
        if (it != keyIdOf_.end()) return it->second;
        int id = static_cast<int>(keyText_.size());
        keyIdOf_.emplace(key, id);
        keyText_.push_back(key);
        return id;
    }

    void addKey(std::vector<int>& keys, const std::string& key) const {
        keys.push_back(internKey(key));
    }

    int internStmtKey(const std::string& key) {
        auto it = stmtKeyToId_.find(key);
        if (it != stmtKeyToId_.end()) return it->second;
        int id = stmtKeyCount_++;
        stmtKeyToId_.emplace(key, id);
        return id;
    }

    void appendVarKey(std::string& out, const Target& t, const std::string& id,
                      const std::string& name) const {
        auto it = resolver.varOwner.find(id);
        out += "Var{";
        out += it == resolver.varOwner.end() ? t.name : it->second;
        out += "}.";
        out += name;
    }

    void appendListKey(std::string& out, const Target& t, const std::string& id,
                       const std::string& name) const {
        auto it = resolver.listOwner.find(id);
        out += "List{";
        out += it == resolver.listOwner.end() ? t.name : it->second;
        out += "}.";
        out += name;
    }

    std::string stageActorName() const {
        const Target* stage = p.stage();
        if (stage) return stage->name;
        if (!p.targets.empty()) return p.targets.front().name;
        return "";
    }

    std::string attrKey(const std::string& actor, const std::string& type,
                        const std::string& param = "") const {
        return "A:" + actor + ":" + type + ":" + param;
    }

    std::string varKey(const Target& t, const std::string& id,
                       const std::string& name) const {
        return "V:" + resolver.variableKey(t, id, name);
    }

    std::string listKey(const Target& t, const std::string& id,
                        const std::string& name) const {
        return "L:" + resolver.listKey(t, id, name);
    }

    static std::string paramKey(const std::string& scope, const std::string& name) {
        return "P:" + scope + ":" + name;
    }

    // ------------------------- CFG construction ---------------------------

    std::string canonicalExprBlock(const Target& t, const Block& b) const {
        std::string out;
        out.reserve(32);
        out += b.opcode;
        out += "(";
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            out += k;
            out += "=";
            if (in.isLiteral) {
                if (in.literalType == 12) {
                    out += "V:";
                    appendVarKey(out, t, in.literalId, in.literalValue);
                } else if (in.literalType == 13) {
                    out += "L:";
                    appendListKey(out, t, in.literalId, in.literalValue);
                } else {
                    out += std::to_string(in.literalType);
                    out += ":";
                    out += in.literalValue;
                }
            } else if (!in.blockId.empty()) {
                if (const Block* c = t.getBlock(in.blockId)) {
                    out += canonicalExprBlock(t, *c);
                }
            }
            out += ",";
        }
        out += "|";
        for (const auto& [k, f] : b.fields) {
            out += k;
            out += ":";
            if ((k == "VARIABLE" || k == "LIST") && !f.id.empty()) {
                if (k == "VARIABLE")
                    appendVarKey(out, t, f.id, f.value);
                else
                    appendListKey(out, t, f.id, f.value);
            } else {
                out += f.value;
            }
            out += ",";
        }
        if (b.hasMutation || !b.mutation.proccode.empty()) {
            out += "M:";
            out += b.mutation.proccode;
            out += (b.mutation.warp ? ":warp" : ":nowarp");
        }
        out += ")";
        return out;
    }

    std::string canonicalChain(const Target& t, const std::string& startId) const {
        if (startId.empty()) return {};
        std::string out;
        const std::string* id = &startId;
        std::unordered_set<const Block*> visited;
        while (id && !id->empty()) {
            const Block* b = t.getBlock(*id);
            if (!b || !visited.insert(b).second) break;
            out += canonicalStmtKey(t, *b);
            out += ";";
            id = &b->next;
        }
        return out;
    }

    const std::string& canonicalStmtKey(const Target& t, const Block& b) const {
        static const std::string stopThis = "StopThisScript()";
        static const std::string stopOthers = "StopOtherScriptsInSprite()";
        static const std::string stopAll = "StopAll()";
        auto cached = canonStmtCache_.find(&b);
        if (cached != canonStmtCache_.end()) return cached->second;
        if (b.opcode == "control_stop") {
            std::string opt = fieldValue(b, "STOP_OPTION");
            if (opt == "this script") return stopThis;
            if (opt == "other scripts in sprite" || opt == "other scripts in stage")
                return stopOthers;
            return stopAll;
        }
        std::string out = b.opcode;
        out.reserve(48);
        out += "(";
        for (const auto& [k, in] : b.inputs) {
            out += k;
            out += "=";
            if (k == "SUBSTACK" || k == "SUBSTACK2") {
                if (!in.blockId.empty()) {
                    out += "[";
                    out += canonicalChain(t, in.blockId);
                    out += "]";
                }
            } else if (in.isLiteral) {
                if (in.literalType == 12) {
                    out += "V:";
                    appendVarKey(out, t, in.literalId, in.literalValue);
                } else if (in.literalType == 13) {
                    out += "L:";
                    appendListKey(out, t, in.literalId, in.literalValue);
                } else {
                    out += std::to_string(in.literalType);
                    out += ":";
                    out += in.literalValue;
                }
            } else if (!in.blockId.empty()) {
                if (const Block* c = t.getBlock(in.blockId)) {
                    out += canonicalExprBlock(t, *c);
                }
            }
            out += ",";
        }
        out += "|";
        for (const auto& [k, f] : b.fields) {
            out += k;
            out += ":";
            if ((k == "VARIABLE" || k == "LIST") && !f.id.empty()) {
                if (k == "VARIABLE")
                    appendVarKey(out, t, f.id, f.value);
                else
                    appendListKey(out, t, f.id, f.value);
            } else {
                out += f.value;
            }
            out += ",";
        }
        if (b.opcode == "procedures_call") {
            out += "M:";
            out += b.mutation.proccode;
        }
        out += ")";
        auto inserted = canonStmtCache_.emplace(&b, std::move(out));
        return inserted.first->second;
    }

    int addRawNode(SliceNodeKind kind, const Target* actor, const Block* block) {
        int id = static_cast<int>(nodes.size());
        nodes.emplace_back();
        nodes.back().id = id;
        nodes.back().kind = kind;
        nodes.back().actor = actor;
        nodes.back().block = block;
        succ.emplace_back();
        pred.emplace_back();
        pdgSucc.emplace_back();
        pdgPred.emplace_back();
        return id;
    }

    void addEdge(int from, int to) {
        succ[from].push_back(to);
        pred[to].push_back(from);
    }

    static void sortUnique(std::vector<int>& v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
    }

    void normalizeGraph() {
        for (auto& v : succ) sortUnique(v);
        for (auto& v : pred) sortUnique(v);
    }

    int addStmtNode(const Target& t, const Block& b, const std::string& scopeId,
                    bool looseExpr = false) {
        int id = addRawNode(SliceNodeKind::Stmt, &t, &b);
        nodes[id].looseExpr = looseExpr;
        nodes[id].procScopeId = scopeId;
        if (looseExpr) {
            std::string key = "ExprStmt(";
            key += canonicalExprBlock(t, b);
            key += ")";
            nodes[id].stmtKeyId = internStmtKey(key);
        } else {
            nodes[id].stmtKeyId = internStmtKey(canonicalStmtKey(t, b));
        }
        for (int pnode : current) addEdge(pnode, id);
        current = {id};
        return id;
    }

    int getOrCreateProcNode(const Target& t, const std::string& procCode,
                            const Block* defBlock, const ProcedureInfo* pi,
                            const std::string& scopeId) {
        std::string key = t.name + "|" + normalizeProccode(procCode);
        auto it = procNodes.find(key);
        int id;
        if (it == procNodes.end()) {
            id = addRawNode(SliceNodeKind::Procedure, &t, defBlock);
            procNodes[key] = id;
        } else {
            id = it->second;
        }
        nodes[id].procKey = key;
        if (defBlock) nodes[id].block = defBlock;
        if (pi) {
            nodes[id].procInfo = pi;
            nodes[id].procScopeId = scopeId;
        }
        return id;
    }

    int getOrCreateMessageNode(const Target& t, const std::string& name) {
        auto it = messageNodes.find(name);
        if (it != messageNodes.end()) return it->second;
        int id = addRawNode(SliceNodeKind::Message, &t, nullptr);
        nodes[id].messageName = name;
        messageNodes[name] = id;
        return id;
    }

    int getOrCreateCloneNode(const std::string& actorName) {
        auto it = cloneNodes.find(actorName);
        if (it != cloneNodes.end()) return it->second;
        const Target* actor = p.findTarget(actorName);
        int id = addRawNode(SliceNodeKind::CloneEvent, actor, nullptr);
        nodes[id].cloneName = actorName;
        cloneNodes[actorName] = id;
        return id;
    }

    void addEdgeToExitFromCurrent() {
        for (int n : current) addEdge(n, 1);
        current.clear();
    }

    void addEdgeToNodeFromCurrent(int nodeId) {
        for (int n : current) addEdge(n, nodeId);
        current = {nodeId};
    }

    void collectCloneNames(const Target& t, const Block& b,
                           std::vector<std::string>& names) const {
        for (const auto& [k, in] : b.inputs) {
            if (in.isLiteral && (in.literalType == 10 || in.literalType == 11)) {
                names.push_back(in.literalValue);
            } else if (!in.blockId.empty()) {
                const Block* c = t.getBlock(in.blockId);
                if (c) collectCloneNames(t, *c, names);
            }
        }
    }

    void visitChain(const Target& t, const std::string& startId,
                    const std::string& scopeId) {
        std::string id = startId;
        std::unordered_set<std::string> visited;
        while (!id.empty() && visited.insert(id).second) {
            const Block* b = t.getBlock(id);
            if (!b) break;
            if (b->shadow || isMenuOpcode(b->opcode)) break;
            if (b->opcode == "procedures_definition" ||
                b->opcode == "procedures_prototype") {
                break;
            }
            const std::string& op = b->opcode;
            if (op == "control_forever") {
                int nid = addStmtNode(t, *b, scopeId);
                auto it = b->inputs.find("SUBSTACK");
                if (it != b->inputs.end() && !it->second.blockId.empty())
                    visitChain(t, it->second.blockId, scopeId);
                addEdgeToNodeFromCurrent(nid);
                addEdgeToExitFromCurrent();
                // current cleared here.
            } else if (op == "control_repeat") {
                int nid = addStmtNode(t, *b, scopeId);
                auto it = b->inputs.find("SUBSTACK");
                if (it != b->inputs.end() && !it->second.blockId.empty())
                    visitChain(t, it->second.blockId, scopeId);
                addEdgeToNodeFromCurrent(nid);
            } else if (op == "control_wait_until") {
                int nid = addStmtNode(t, *b, scopeId);
                addEdgeToExitFromCurrent();
                current = {nid};
            } else if (op == "control_repeat_until") {
                int nid = addStmtNode(t, *b, scopeId);
                auto it = b->inputs.find("SUBSTACK");
                if (it != b->inputs.end() && !it->second.blockId.empty())
                    visitChain(t, it->second.blockId, scopeId);
                addEdgeToNodeFromCurrent(nid);
                addEdge(nid, 1);
            } else if (op == "control_if") {
                int nid = addStmtNode(t, *b, scopeId);
                auto it = b->inputs.find("SUBSTACK");
                if (it != b->inputs.end() && !it->second.blockId.empty())
                    visitChain(t, it->second.blockId, scopeId);
                current.insert(nid);
            } else if (op == "control_if_else") {
                int nid = addStmtNode(t, *b, scopeId);
                auto it1 = b->inputs.find("SUBSTACK");
                if (it1 != b->inputs.end() && !it1->second.blockId.empty())
                    visitChain(t, it1->second.blockId, scopeId);
                std::set<int> endThen = current;
                current = {nid};
                auto it2 = b->inputs.find("SUBSTACK2");
                if (it2 != b->inputs.end() && !it2->second.blockId.empty())
                    visitChain(t, it2->second.blockId, scopeId);
                for (int n : endThen) current.insert(n);
            } else if (op == "control_create_clone_of") {
                int nid = addStmtNode(t, *b, scopeId);
                std::vector<std::string> names;
                const Input* in = getInput(*b, "CLONE_OPTION");
                if (in && !in->blockId.empty()) {
                    const Block* menu = t.getBlock(in->blockId);
                    if (menu && menu->shadow) {
                        std::string val = fieldValue(*menu, "CLONE_OPTION");
                        if (val.empty() && !menu->fields.empty())
                            val = menu->fields.begin()->second.value;
                        if (val == "_myself_") names.push_back(t.name);
                        else if (!val.empty()) names.push_back(val);
                    } else if (const Block* expr = t.getBlock(in->blockId)) {
                        collectCloneNames(t, *expr, names);
                        if (names.size() == 1) {
                            if (names[0] == "_myself_") names[0] = t.name;
                        }
                    }
                } else if (in && in->isLiteral) {
                    if (in->literalValue == "_myself_") names.push_back(t.name);
                    else if (!in->literalValue.empty()) names.push_back(in->literalValue);
                }
                if (names.size() == 1) {
                    if (names[0] == "_myself_") names[0] = t.name;
                    int cid = getOrCreateCloneNode(names[0]);
                    addEdge(cid, 1);
                    addEdge(nid, cid);
                } else {
                    for (const auto& actor : p.targets) {
                        if (actor.isStage) continue;
                        int cid = getOrCreateCloneNode(actor.name);
                        addEdge(cid, 1);
                        addEdge(nid, cid);
                    }
                }
            } else if (op == "control_delete_this_clone" ||
                       (op == "control_stop" &&
                        fieldValue(*b, "STOP_OPTION") != "other scripts in sprite" &&
                        fieldValue(*b, "STOP_OPTION") != "other scripts in stage")) {
                int nid = addStmtNode(t, *b, scopeId);
                addEdge(nid, 1);
            } else if (op == "event_broadcast" || op == "event_broadcastandwait") {
                int nid = addStmtNode(t, *b, scopeId);
                std::string msgName;
                bool literal = false;
                const Input* bin = getInput(*b, "BROADCAST_INPUT");
                if (bin && bin->isLiteral &&
                    (bin->literalType == 11 || bin->literalType == 10)) {
                    msgName = bin->literalValue;
                    literal = true;
                }
                if (literal) {
                    int mid = getOrCreateMessageNode(t, msgName);
                    addEdge(mid, 1);
                    addEdge(nid, mid);
                } else {
                    expressionBroadcasts.push_back(nid);
                }
            } else if (op == "procedures_call") {
                int nid = addStmtNode(t, *b, scopeId);
                std::string procCode = b->mutation.proccode;
                int procId = getOrCreateProcNode(t, procCode, nullptr, nullptr, scopeId);
                addEdge(nid, procId);
                int retId = addRawNode(SliceNodeKind::CallReturn, &t, b);
                nodes[retId].stmtKeyId = internStmtKey(canonicalStmtKey(t, *b));
                nodes[retId].procScopeId = scopeId;
                current = {retId};
                callReturnProc.emplace_back(retId, procId);
            } else {
                addStmtNode(t, *b, scopeId);
            }
            id = b->next;
        }
    }

    int getProcedureInfoForBlock(const Target& t, const std::string& defId) const {
        for (size_t i = 0; i < t.procedures.size(); ++i) {
            if (t.procedures[i].defBlockId == defId)
                return static_cast<int>(i);
        }
        return -1;
    }

    void buildCFG() {
        addRawNode(SliceNodeKind::Entry, nullptr, nullptr); // id 0
        addRawNode(SliceNodeKind::Exit, nullptr, nullptr);  // id 1

        for (const auto& t : p.targets) {
            // ProcedureDefinitionList is visited before ScriptList in LitterBox.
            for (const auto& pi : t.procedures) {
                const Block* def = t.getBlock(pi.defBlockId);
                if (!def) continue;
                int procId = getOrCreateProcNode(t, pi.proccode, def, &pi, pi.defBlockId);
                current = {procId};
                if (!def->next.empty()) visitChain(t, def->next, pi.defBlockId);
                procEnds[procId] = current;
            }

            for (const auto& sid : t.scripts) {
                const Block* root = t.getBlock(sid);
                if (!root || root->shadow || isMenuOpcode(root->opcode)) continue;
                if (root->opcode == "procedures_definition" ||
                    root->opcode == "procedures_prototype") continue;

                if (isEventOpcode(root->opcode)) {
                    // Visit event (creates handler node and resets current).
                    if (root->opcode == "event_whenbroadcastreceived") {
                        std::string msgName = fieldValue(*root, "BROADCAST_OPTION");
                        int mid = getOrCreateMessageNode(t, msgName);
                        receivedMessages.push_back(mid);
                        addEdge(mid, 1);
                        current = {mid};
                    } else if (root->opcode == "control_start_as_clone") {
                        int cid = getOrCreateCloneNode(t.name);
                        addEdge(cid, 1);
                        current = {cid};
                    } else if (root->opcode == "event_whengreaterthan" ||
                               root->opcode == "when_volume_over") {
                        int nid = addRawNode(SliceNodeKind::AttrEvent, &t, root);
                        addEdge(0, nid);
                        addEdge(nid, 1);
                        current = {nid};
                    } else {
                        int nid = addRawNode(SliceNodeKind::Event, &t, root);
                        if (root->opcode == "event_whenbackdropswitchesto") {
                            // ControlFlowGraphVisitor uses addEventHandler (no entry edge).
                        } else {
                            addEdge(0, nid);
                        }
                        addEdge(nid, 1);
                        current = {nid};
                    }
                    if (!root->next.empty()) visitChain(t, root->next, root->id);
                    addEdgeToExitFromCurrent();
                } else if (isExpressionOpcode(root->opcode)) {
                    addStmtNode(t, *root, root->id, true);
                    addEdgeToExitFromCurrent();
                } else {
                    visitChain(t, root->id, root->id);
                    addEdgeToExitFromCurrent();
                }
            }
        }

        // addMissingEdgesToExit
        for (int n : current) addEdge(n, 1);
        current.clear();

        // connectCustomBlockCalls
        for (auto [retId, procId] : callReturnProc) {
            auto it = procEnds.find(procId);
            if (it != procEnds.end()) {
                for (int endNode : it->second) addEdge(endNode, retId);
            } else {
                addEdge(procId, retId);
            }
        }
        // connectBroadcastExpressions
        for (int bc : expressionBroadcasts) {
            for (int handler : receivedMessages) {
                addEdge(handler, 1);
                addEdge(bc, handler);
            }
        }
        // fixDetachedEntryExit
        if (succ[0].empty() && pred[0].empty()) addEdge(0, 1);
        normalizeGraph();
        stmtKeyCount_ = static_cast<int>(stmtKeyToId_.size());
        stmtKeyToId_.clear();
        canonStmtCache_.clear();
    }

    // ------------------------- defs / uses -------------------------------

    void walkVarExpr(const Target& t, const Block& b,
                     std::vector<int>& uses) const {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        const std::string& op = b.opcode;
        if (op == "sensing_of") {
            std::string prop = fieldValue(b, "PROPERTY");
            const Input* objIn = getInput(b, "OBJECT");
            if (!isFixedAttributeName(prop) && objIn) {
                if (!objIn->blockId.empty()) {
                    const Block* menu = t.getBlock(objIn->blockId);
                    if (menu && menu->shadow) {
                        std::string owner = fieldValue(*menu, "OBJECT");
                        if (owner.empty() && !menu->fields.empty())
                            owner = menu->fields.begin()->second.value;
                        if (!owner.empty())
                            addKey(uses, "VQ:" + owner + ":" + prop);
                    } else if (menu) {
                        walkVarExpr(t, *menu, uses);
                    }
                }
            } else if (objIn) {
                // AttributeFromFixed is not an Identifier; element choice expression still
                // visited below.
            }
            if (objIn && !objIn->blockId.empty()) {
                const Block* child = t.getBlock(objIn->blockId);
                if (child && !child->shadow) walkVarExpr(t, *child, uses);
            }
            return;
        }
        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
            return;
        }
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            addVarInputUses(t, in, uses);
        }
    }

    void addVarInputUses(const Target& t, const Input& in,
                         std::vector<int>& uses) const {
        if (in.isLiteral) {
            if (in.literalType == 12) {
                addKey(uses, varKey(t, in.literalId, in.literalValue));
            } else if (in.literalType == 13) {
                // VariableUseVisitor's visit(Qualified) skips ScratchList.
            }
            return;
        }
        if (in.blockId.empty()) return;
        const Block* child = t.getBlock(in.blockId);
        if (!child) return;
        walkVarExpr(t, *child, uses);
    }

    void walkVarStmt(const Target& t, const Block& b,
                     std::vector<int>& uses) const {
        const std::string& op = b.opcode;
        auto walkInput = [&](const std::string& name) {
            if (const Input* in = getInput(b, name)) addVarInputUses(t, *in, uses);
        };
        if (op == "data_setvariableto") {
            walkInput("VALUE");
            return;
        }
        if (op == "data_changevariableby") {
            addKey(uses, varKey(t, getFieldId(b, "VARIABLE"), fieldValue(b, "VARIABLE")));
            walkInput("VALUE");
            return;
        }
        if (op == "data_showvariable" || op == "data_hidevariable") return;
        if (op == "sensing_of") {
            walkVarExpr(t, b, uses);
            return;
        }
        if (op == "control_forever") return;
        if (op == "control_if" || op == "control_if_else" || op == "control_repeat_until") {
            walkInput("CONDITION");
            return;
        }
        if (op == "control_repeat") {
            walkInput("TIMES");
            return;
        }
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            addVarInputUses(t, in, uses);
        }
    }

    void walkListExpr(const Target& t, const Block& b,
                      std::vector<int>& uses) const {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        const std::string& op = b.opcode;
        if (op == "sensing_of") return;
        if (op == "data_itemoflist" || op == "data_itemnumoflist" ||
            op == "data_lengthoflist" || op == "data_listcontainsitem") {
            addKey(uses, listKey(t, getFieldId(b, "LIST"), fieldValue(b, "LIST")));
            for (const auto& [k, in] : b.inputs) {
                if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
                addListInputUses(t, in, uses);
            }
            return;
        }
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            addListInputUses(t, in, uses);
        }
    }

    void addListInputUses(const Target& t, const Input& in,
                          std::vector<int>& uses) const {
        if (in.isLiteral) {
            if (in.literalType == 13) {
                addKey(uses, listKey(t, in.literalId, in.literalValue));
            }
            return;
        }
        if (in.blockId.empty()) return;
        const Block* child = t.getBlock(in.blockId);
        if (!child) return;
        walkListExpr(t, *child, uses);
    }

    void walkListStmt(const Target& t, const Block& b,
                      std::vector<int>& uses) const {
        const std::string& op = b.opcode;
        auto walkInput = [&](const std::string& name) {
            if (const Input* in = getInput(b, name)) addListInputUses(t, *in, uses);
        };
        if (op == "procedures_definition" || op == "sensing_of") return;
        if (op == "data_addtolist") {
            addKey(uses, listKey(t, getFieldId(b, "LIST"), fieldValue(b, "LIST")));
            return;
        }
        if (op == "data_deleteoflist") {
            addKey(uses, listKey(t, getFieldId(b, "LIST"), fieldValue(b, "LIST")));
            walkInput("INDEX");
            return;
        }
        if (op == "data_deletealloflist" || op == "data_hidelist" ||
            op == "data_showlist") {
            return;
        }
        if (op == "data_insertatlist" || op == "data_replaceitemoflist") {
            addKey(uses, listKey(t, getFieldId(b, "LIST"), fieldValue(b, "LIST")));
            walkInput("INDEX");
            return;
        }
        if (op == "control_forever") return;
        if (op == "control_if" || op == "control_if_else" || op == "control_repeat_until") {
            walkInput("CONDITION");
            return;
        }
        if (op == "control_repeat") {
            walkInput("TIMES");
            return;
        }
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            addListInputUses(t, in, uses);
        }
    }

    void walkParamExpr(const Target& t, const Block& b,
                       const std::string& scope, std::vector<int>& uses) const {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        if (b.opcode == "argument_reporter_string_number" ||
            b.opcode == "argument_reporter_boolean") {
            addKey(uses, paramKey(scope, fieldValue(b, "VALUE")));
            return;
        }
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            addParamInputUses(t, in, scope, uses);
        }
    }

    void addParamInputUses(const Target& t, const Input& in,
                           const std::string& scope, std::vector<int>& uses) const {
        if (in.isLiteral) return;
        if (in.blockId.empty()) return;
        const Block* child = t.getBlock(in.blockId);
        if (!child) return;
        walkParamExpr(t, *child, scope, uses);
    }

    // ParameterUseVisitor does not override statement methods except ProcedureDefinition,
    // so it visits the entire statement AST including nested substacks.  Cache the
    // result per AST node so nested statements are not re-walked for every ancestor.
    const std::vector<int>& paramStmtUses(const Target& t, const Block& b,
                                          const std::string& scope) const {
        static const std::vector<int> emptyKeys;
        auto cached = paramStmtCache_.find(&b);
        if (cached != paramStmtCache_.end() && cached->second.scope == scope) {
            return cached->second.keys;
        }
        if (noParamStmtCache_.find(&b) != noParamStmtCache_.end()) return emptyKeys;
        std::vector<int> keys;
        if (!b.shadow && !isMenuOpcode(b.opcode)) {
            if (b.opcode == "argument_reporter_string_number" ||
                b.opcode == "argument_reporter_boolean") {
                addKey(keys, paramKey(scope, fieldValue(b, "VALUE")));
            } else {
                for (const auto& [k, in] : b.inputs) {
                    if (k == "SUBSTACK" || k == "SUBSTACK2") {
                        if (!in.blockId.empty()) {
                            std::string id = in.blockId;
                            std::unordered_set<std::string> visited;
                            while (!id.empty() && visited.insert(id).second) {
                                const Block* sb = t.getBlock(id);
                                if (!sb) break;
                                const std::vector<int>& sub = paramStmtUses(t, *sb, scope);
                                keys.insert(keys.end(), sub.begin(), sub.end());
                                id = sb->next;
                            }
                        }
                        continue;
                    }
                    addParamInputUses(t, in, scope, keys);
                }
            }
        }
        sortUnique(keys);
        if (keys.empty()) {
            noParamStmtCache_.insert(&b);
            return emptyKeys;
        }
        ParamUseCacheEntry& slot = paramStmtCache_[&b];
        slot.scope = scope;
        slot.keys = std::move(keys);
        return slot.keys;
    }

    // Attribute uses on expressions (AttributeUseVisitor).
    void walkAttrExpr(const Target& t, const Target& actor, const Block& b,
                      std::vector<int>& uses) const {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        const std::string& op = b.opcode;
        const std::string& actorName = actor.name;
        if (op == "motion_xposition") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            return;
        }
        if (op == "motion_yposition") {
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            return;
        }
        if (op == "motion_direction") {
            addKey(uses, attrKey(actorName, "ROTATION"));
            return;
        }
        if (op == "looks_size") {
            addKey(uses, attrKey(actorName, "SIZE"));
            return;
        }
        if (op == "sound_volume") {
            addKey(uses, attrKey(actorName, "VOLUME"));
            return;
        }
        if (op == "sensing_timer") {
            addKey(uses, attrKey(stageActorName(), "TIMER"));
            return;
        }
        if (op == "looks_costumenumbername") {
            addKey(uses, attrKey(actorName, "COSTUME"));
            return;
        }
        if (op == "looks_backdropnumbername") {
            addKey(uses, attrKey(stageActorName(), "BACKDROP"));
            return;
        }
        if (op == "sensing_distanceto") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            return;
        }
        if (op == "videoSensing_videoOn") {
            addKey(uses, attrKey(stageActorName(), "VIDEO_STATE"));
            return;
        }
        if (op == "sensing_of") {
            std::string prop = fieldValue(b, "PROPERTY");
            std::string targetActor = actorName;
            const Input* obj = getInput(b, "OBJECT");
            if (obj && !obj->blockId.empty()) {
                const Block* menu = t.getBlock(obj->blockId);
                if (menu && menu->shadow) {
                    std::string val = fieldValue(*menu, "OBJECT");
                    if (val.empty() && !menu->fields.empty())
                        val = menu->fields.begin()->second.value;
                    if (val == "_stage_") targetActor = stageActorName();
                    else if (!val.empty()) targetActor = val;
                }
            }
            if (prop == "x position") addKey(uses, attrKey(targetActor, "POSITION_X"));
            else if (prop == "y position") addKey(uses, attrKey(targetActor, "POSITION_Y"));
            else if (prop == "size") addKey(uses, attrKey(targetActor, "SIZE"));
            else if (prop == "direction") addKey(uses, attrKey(targetActor, "ROTATION"));
            else if (prop == "costume #" || prop == "costume name")
                addKey(uses, attrKey(targetActor, "COSTUME"));
            else if (prop == "volume") addKey(uses, attrKey(targetActor, "VOLUME"));
            else if (prop == "backdrop name" || prop == "backdrop #")
                addKey(uses, attrKey(stageActorName(), "BACKDROP"));
            return;
        }
        if (op == "sensing_touchingobject") {
            const Input* in = getInput(b, "TOUCHINGOBJECTMENU");
            if (in && !in->blockId.empty()) {
                const Block* menu = t.getBlock(in->blockId);
                if (menu && menu->shadow) {
                    std::string val = fieldValue(*menu, "TOUCHINGOBJECTMENU");
                    if (val.empty() && !menu->fields.empty())
                        val = menu->fields.begin()->second.value;
                    if (val != "_mouse_" && val != "_edge_") {
                        addKey(uses, attrKey(actorName, "VISIBILITY"));
                    }
                } else if (menu) {
                    // AsTouchable(expression); visit expression.
                    walkAttrExpr(t, actor, *menu, uses);
                }
            }
            return;
        }
        if (op == "sensing_touchingcolor" || op == "sensing_coloristouchingcolor") {
            for (const char* key : {"COLOR", "COLOR2"}) {
                const Input* in = getInput(b, key);
                if (in && !in->blockId.empty()) {
                    const Block* child = t.getBlock(in->blockId);
                    if (child) walkAttrExpr(t, actor, *child, uses);
                }
            }
            return;
        }
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            if (!in.blockId.empty()) {
                const Block* child = t.getBlock(in.blockId);
                if (child && !child->shadow) walkAttrExpr(t, actor, *child, uses);
            }
        }
    }

    void addAttrInputUses(const Target& t, const Target& actor, const Input& in,
                          std::vector<int>& uses) const {
        if (in.isLiteral) return;
        if (in.blockId.empty()) return;
        const Block* child = t.getBlock(in.blockId);
        if (!child) return;
        walkAttrExpr(t, actor, *child, uses);
    }

    void walkAttrStmt(const Target& t, const Target& actor, const Block& b,
                      std::vector<int>& uses) const {
        const std::string& op = b.opcode;
        const std::string& actorName = actor.name;
        auto walkInput = [&](const std::string& name) {
            if (const Input* in = getInput(b, name))
                addAttrInputUses(t, actor, *in, uses);
        };
        if (op == "procedures_definition") return;
        if (op == "control_forever") return;
        if (op == "control_if" || op == "control_if_else" ||
            op == "control_repeat_until" || op == "control_wait_until") {
            walkInput("CONDITION");
            return;
        }
        if (op == "control_repeat") {
            walkInput("TIMES");
            return;
        }
        if (op == "sensing_askandwait") {
            addKey(uses, attrKey(actorName, "VISIBILITY"));
            walkInput("QUESTION");
            return;
        }
        if (op == "looks_say" || op == "looks_sayforsecs") {
            addKey(uses, attrKey(actorName, "VISIBILITY"));
            walkInput("MESSAGE");
            if (op == "looks_sayforsecs") walkInput("SECS");
            return;
        }
        if (op == "motion_changexby") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            return;
        }
        if (op == "motion_changeyby") {
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            return;
        }
        if (op == "motion_movesteps") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            addKey(uses, attrKey(actorName, "ROTATION"));
            return;
        }
        if (op == "motion_glideto" || op == "motion_glidesecstoxy") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            return;
        }
        if (op == "motion_pointtowards") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            return;
        }
        if (op == "motion_ifonedgebounce") {
            addKey(uses, attrKey(actorName, "POSITION_X"));
            addKey(uses, attrKey(actorName, "POSITION_Y"));
            addKey(uses, attrKey(actorName, "ROTATION"));
            return;
        }
        if (op == "motion_turnleft" || op == "motion_turnright") {
            addKey(uses, attrKey(actorName, "ROTATION"));
            return;
        }
        if (op == "motion_pointindirection") {
            walkInput("DIRECTION");
            return;
        }
        if (op == "looks_nextcostume") {
            addKey(uses, attrKey(actorName, "COSTUME"));
            return;
        }
        if (op == "looks_nextbackdrop") {
            addKey(uses, attrKey(stageActorName(), "BACKDROP"));
            return;
        }
        if (op == "looks_changesizeby") {
            addKey(uses, attrKey(actorName, "SIZE"));
            return;
        }
        if (op == "looks_changeeffectby") {
            addKey(uses, attrKey(actorName, "GRAPHIC_EFFECT", fieldValue(b, "EFFECT")));
            return;
        }
        if (op == "sound_changeeffectby") {
            addKey(uses, attrKey(actorName, "SOUND_EFFECT", fieldValue(b, "EFFECT")));
            return;
        }
        if (op == "sound_changevolumeby") {
            addKey(uses, attrKey(actorName, "VOLUME"));
            return;
        }
        if (op == "looks_goforwardbackwardlayers") {
            addKey(uses, attrKey(actorName, "LAYER"));
            return;
        }
        // default: visit all non-substack expression inputs
        for (const auto& [k, in] : b.inputs) {
            if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
            addAttrInputUses(t, actor, in, uses);
        }
    }

    void addAttrDefsStmt(const Target& t, const Target& actor, const Block& b,
                         std::vector<int>& defs) const {
        (void)t;
        const std::string& op = b.opcode;
        const std::string& actorName = actor.name;
        auto effect = [&]() { return fieldValue(b, "EFFECT"); };
        if (op == "looks_hide" || op == "looks_show") {
            addKey(defs, attrKey(actorName, "VISIBILITY"));
        } else if (op == "looks_changeeffectby" || op == "looks_seteffectto") {
            addKey(defs, attrKey(actorName, "GRAPHIC_EFFECT", effect()));
        } else if (op == "looks_cleargraphiceffects") {
            addKey(defs, attrKey(actorName, "GRAPHIC_EFFECT"));
            for (const char* e : {"color", "ghost", "brightness", "whirl", "fisheye",
                                  "pixelate", "mosaic"})
                addKey(defs, attrKey(actorName, "GRAPHIC_EFFECT", e));
        } else if (op == "sound_changeeffectby" || op == "sound_seteffectto") {
            addKey(defs, attrKey(actorName, "SOUND_EFFECT", effect()));
        } else if (op == "sound_cleareffects") {
            addKey(defs, attrKey(actorName, "SOUND_EFFECT"));
            addKey(defs, attrKey(actorName, "SOUND_EFFECT", "pitch"));
            addKey(defs, attrKey(actorName, "SOUND_EFFECT", "pan left/right"));
        } else if (op == "sound_setvolumeto" || op == "sound_changevolumeby") {
            addKey(defs, attrKey(actorName, "VOLUME"));
        } else if (op == "looks_goforwardbackwardlayers" || op == "looks_gotofrontback") {
            addKey(defs, attrKey(actorName, "LAYER"));
        } else if (op == "motion_changexby" || op == "motion_setx") {
            addKey(defs, attrKey(actorName, "POSITION_X"));
        } else if (op == "motion_changeyby" || op == "motion_sety") {
            addKey(defs, attrKey(actorName, "POSITION_Y"));
        } else if (op == "motion_gotoxy" || op == "motion_movesteps" ||
                   op == "motion_goto" || op == "motion_glideto" ||
                   op == "motion_glidesecstoxy") {
            addKey(defs, attrKey(actorName, "POSITION_X"));
            addKey(defs, attrKey(actorName, "POSITION_Y"));
        } else if (op == "motion_ifonedgebounce") {
            addKey(defs, attrKey(actorName, "POSITION_X"));
            addKey(defs, attrKey(actorName, "POSITION_Y"));
            addKey(defs, attrKey(actorName, "ROTATION"));
        } else if (op == "motion_turnleft" || op == "motion_turnright" ||
                   op == "motion_pointindirection" || op == "motion_pointtowards") {
            addKey(defs, attrKey(actorName, "ROTATION"));
        } else if (op == "motion_setrotationstyle") {
            addKey(defs, attrKey(actorName, "ROTATION_STYLE"));
        } else if (op == "sensing_setdragmode") {
            addKey(defs, attrKey(actorName, "DRAG_MODE"));
        } else if (op == "looks_nextcostume" || op == "looks_switchcostumeto") {
            addKey(defs, attrKey(actorName, "COSTUME"));
        } else if (op == "looks_changesizeby" || op == "looks_setsizeto") {
            addKey(defs, attrKey(actorName, "SIZE"));
        } else if (op == "looks_nextbackdrop" || op == "looks_switchbackdropto" ||
                   op == "looks_switchbackdroptoandwait") {
            addKey(defs, attrKey(stageActorName(), "BACKDROP"));
        } else if (op == "sensing_resettimer") {
            addKey(defs, attrKey(stageActorName(), "TIMER"));
        } else if (op == "sound_stopallsounds") {
            addKey(defs, attrKey(actorName, "SOUND_STATE"));
        } else if (op == "videoSensing_videoToggle") {
            addKey(defs, attrKey(stageActorName(), "VIDEO_STATE"));
        } else if (op == "videoSensing_setVideoTransparency") {
            addKey(defs, attrKey(stageActorName(), "VIDEO_TRANSPARENCY"));
        }
    }

    void computeDefsUses() {
        for (auto& n : nodes) {
            std::vector<int> defs;
            std::vector<int> uses;
            if (n.kind == SliceNodeKind::Stmt && n.actor && n.block) {
                const Target& t = *n.actor;
                const Block& b = *n.block;
                if (n.looseExpr) {
                    walkVarExpr(t, b, uses);
                    walkListExpr(t, b, uses);
                    walkParamExpr(t, b, n.procScopeId, uses);
                    walkAttrExpr(t, t, b, uses);
                } else {
                    const std::string& op = b.opcode;
                    if (op == "data_setvariableto" || op == "data_changevariableby") {
                        addKey(defs, varKey(t, getFieldId(b, "VARIABLE"),
                                           fieldValue(b, "VARIABLE")));
                    } else if (op == "sensing_askandwait") {
                        addKey(defs, "VU:answer");
                    } else if (op == "data_addtolist" || op == "data_deletealloflist" ||
                               op == "data_deleteoflist" || op == "data_insertatlist" ||
                               op == "data_replaceitemoflist") {
                        addKey(defs, listKey(t, getFieldId(b, "LIST"),
                                            fieldValue(b, "LIST")));
                    }
                    addAttrDefsStmt(t, t, b, defs);

                    walkVarStmt(t, b, uses);
                    walkListStmt(t, b, uses);
                    const std::vector<int>& paramKeys =
                        paramStmtUses(t, b, n.procScopeId);
                    uses.insert(uses.end(), paramKeys.begin(), paramKeys.end());
                    walkAttrStmt(t, t, b, uses);
                }
            } else if (n.kind == SliceNodeKind::Procedure && n.actor && n.block) {
                const Target& t = *n.actor;
                const ProcedureInfo* pi = n.procInfo;
                if (pi) {
                    for (const auto& name : pi->argNames) {
                        addKey(defs, paramKey(n.procScopeId, name));
                    }
                }
                // VariableDefinitionVisitor / ListDefinitionVisitor recurse directly through
                // the procedure's body statement list. Control statements stop traversal
                // because their generic Stmt visit is a NOP in those visitors.
                std::string id = n.block->next;
                while (!id.empty()) {
                    const Block* sb = t.getBlock(id);
                    if (!sb) break;
                    const std::string& op = sb->opcode;
                    if (op == "data_setvariableto" || op == "data_changevariableby") {
                        addKey(defs, varKey(t, getFieldId(*sb, "VARIABLE"),
                                           fieldValue(*sb, "VARIABLE")));
                    } else if (op == "sensing_askandwait") {
                        addKey(defs, "VU:answer");
                    } else if (op == "data_addtolist" || op == "data_deletealloflist" ||
                               op == "data_deleteoflist" || op == "data_insertatlist" ||
                               op == "data_replaceitemoflist") {
                        addKey(defs, listKey(t, getFieldId(*sb, "LIST"),
                                            fieldValue(*sb, "LIST")));
                    }
                    if (!weightedControlOps().count(op)) {
                        addAttrDefsStmt(t, t, *sb, defs);
                    }
                    id = sb->next;
                }
            } else if ((n.kind == SliceNodeKind::Event ||
                        n.kind == SliceNodeKind::AttrEvent) &&
                       n.actor && n.block) {
                const Target& t = *n.actor;
                const Block& b = *n.block;
                for (const auto& [k, in] : b.inputs) {
                    if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
                    addVarInputUses(t, in, uses);
                    addListInputUses(t, in, uses);
                    addParamInputUses(t, in, n.procScopeId, uses);
                    addAttrInputUses(t, t, in, uses);
                }
                if (n.kind == SliceNodeKind::AttrEvent) {
                    std::string menu = fieldValue(b, "WHENGREATERTHANMENU");
                    if (menu == "TIMER") {
                        addKey(uses, attrKey(stageActorName(), "TIMER"));
                    }
                }
            }
            sortUnique(defs);
            sortUnique(uses);
            n.defs.assign(defs.begin(), defs.end());
            n.uses.assign(uses.begin(), uses.end());
        }
        paramStmtCache_.clear();
        noParamStmtCache_.clear();
    }

    // ------------------------- PDG construction ---------------------------

    bool postDomReachable(int from, int to) const {
        return postDomTin[from] <= postDomTin[to] && postDomTin[to] < postDomTout[from];
    }

    int postDomLCA(int a, int b) const {
        if (postDomDepth[a] < postDomDepth[b]) std::swap(a, b);
        int diff = postDomDepth[a] - postDomDepth[b];
        for (int k = 0; diff != 0; ++k, diff >>= 1) {
            if (diff & 1) a = postDomUp[k][a];
        }
        if (a == b) return a;
        for (int k = static_cast<int>(postDomUp.size()) - 1; k >= 0; --k) {
            if (postDomUp[k][a] != postDomUp[k][b]) {
                a = postDomUp[k][a];
                b = postDomUp[k][b];
            }
        }
        int parent = postDomUp[0][a];
        return parent >= 0 ? parent : 1;
    }

    void buildPostDomTree() {
        int n = static_cast<int>(nodes.size());
        std::vector<std::vector<int>> revSucc(n), revPred(n);
        // Transpose original CFG after removing interprocedural clone/broadcast edges.
        for (int u = 0; u < n; ++u) {
            bool skipClone = nodes[u].kind == SliceNodeKind::Stmt && nodes[u].block &&
                             nodes[u].block->opcode == "control_create_clone_of";
            bool skipBroadcast = nodes[u].kind == SliceNodeKind::Stmt && nodes[u].block &&
                                 nodes[u].block->opcode == "event_broadcast";
            for (int v : succ[u]) {
                if (skipClone && nodes[v].kind == SliceNodeKind::CloneEvent) continue;
                if (skipBroadcast && nodes[v].kind == SliceNodeKind::Message) continue;
                revSucc[v].push_back(u);
                revPred[u].push_back(v);
            }
        }
        int rEntry = 1; // original exit
        // ensureAllNodesReachableFromEntry (in reversed CFG)
        std::vector<char> reachable(n, 0);
        std::vector<int> q;
        q.reserve(n);
        reachable[rEntry] = 1;
        q.push_back(rEntry);
        for (size_t qi = 0; qi < q.size(); ++qi) {
            int x = q[qi];
            for (int y : revSucc[x]) {
                if (!reachable[y]) {
                    reachable[y] = 1;
                    q.push_back(y);
                }
            }
        }
        for (int i = 0; i < n; ++i) {
            if (reachable[i]) continue;
            revSucc[rEntry].push_back(i);
            revPred[i].push_back(rEntry);
            reachable[i] = 1;
            q.clear();
            q.push_back(i);
            for (size_t qi = 0; qi < q.size(); ++qi) {
                int x = q[qi];
                for (int y : revSucc[x]) {
                    if (!reachable[y]) {
                        reachable[y] = 1;
                        q.push_back(y);
                    }
                }
            }
        }

        // DFS postorder -> reverse postorder for the Cooper-Harvey-Kennedy
        // immediate-dominator worklist on the reversed CFG (post-dominators).
        std::vector<int> postorder;
        postorder.reserve(n);
        {
            std::vector<char> seen(n, 0);
            std::vector<int> stNode;
            std::vector<size_t> stNext;
            stNode.reserve(n);
            stNext.reserve(n);
            stNode.push_back(rEntry);
            stNext.push_back(0);
            seen[rEntry] = 1;
            while (!stNode.empty()) {
                int v = stNode.back();
                size_t& idx = stNext.back();
                if (idx < revSucc[v].size()) {
                    int w = revSucc[v][idx++];
                    if (!seen[w]) {
                        seen[w] = 1;
                        stNode.push_back(w);
                        stNext.push_back(0);
                    }
                } else {
                    postorder.push_back(v);
                    stNode.pop_back();
                    stNext.pop_back();
                }
            }
        }
        std::vector<int> rpo(postorder.rbegin(), postorder.rend());
        std::vector<int> rpoIndex(n, 0);
        for (int i = 0; i < n; ++i) rpoIndex[rpo[i]] = i;
        std::vector<int> idom(n, -1);
        idom[rEntry] = rEntry;
        auto intersect = [&](int b1, int b2) {
            while (b1 != b2) {
                while (rpoIndex[b1] > rpoIndex[b2]) b1 = idom[b1];
                while (rpoIndex[b2] > rpoIndex[b1]) b2 = idom[b2];
            }
            return b1;
        };
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t k = 1; k < rpo.size(); ++k) {
                int b = rpo[k];
                if (b == rEntry) continue;
                int newIdom = -1;
                for (int pr : revPred[b]) {
                    if (idom[pr] == -1) continue;
                    if (newIdom == -1) newIdom = pr;
                    else newIdom = intersect(pr, newIdom);
                }
                if (newIdom != -1 && idom[b] != newIdom) {
                    idom[b] = newIdom;
                    changed = true;
                }
            }
        }
        postDomParent.assign(n, -1);
        for (int i = 0; i < n; ++i) {
            if (i == rEntry) continue;
            postDomParent[i] = idom[i] >= 0 ? idom[i] : rEntry;
        }

        std::vector<std::vector<int>> children(n);
        for (int i = 0; i < n; ++i) {
            if (i == rEntry) continue;
            int par = postDomParent[i];
            if (par >= 0) children[par].push_back(i);
        }
        postDomTin.assign(n, 0);
        postDomTout.assign(n, 0);
        postDomDepth.assign(n, 0);
        int timer = 0;
        std::vector<int> stNode;
        std::vector<size_t> stNext;
        stNode.reserve(n);
        stNext.reserve(n);
        postDomTin[rEntry] = timer++;
        stNode.push_back(rEntry);
        stNext.push_back(0);
        while (!stNode.empty()) {
            int v = stNode.back();
            size_t& idx = stNext.back();
            if (idx < children[v].size()) {
                int c = children[v][idx++];
                postDomDepth[c] = postDomDepth[v] + 1;
                postDomTin[c] = timer++;
                stNode.push_back(c);
                stNext.push_back(0);
            } else {
                postDomTout[v] = timer;
                stNode.pop_back();
                stNext.pop_back();
            }
        }
        int log = 1;
        while ((1 << log) <= n && log < 30) ++log;
        postDomUp.assign(log, std::vector<int>(n, rEntry));
        for (int i = 0; i < n; ++i) {
            postDomUp[0][i] = postDomParent[i] >= 0 ? postDomParent[i] : i;
        }
        for (int k = 1; k < log; ++k) {
            for (int i = 0; i < n; ++i) {
                postDomUp[k][i] = postDomUp[k - 1][postDomUp[k - 1][i]];
            }
        }
    }

    void buildCDG() {
        int n = static_cast<int>(nodes.size());
        buildPostDomTree();
        std::vector<std::vector<int>> cdgSucc(n);
        std::vector<std::pair<int, int>> S;
        size_t edgeCount = 0;
        for (const auto& v : succ) edgeCount += v.size();
        S.reserve(edgeCount);
        for (int u = 0; u < n; ++u) {
            for (int v : succ[u]) {
                if (!postDomReachable(v, u)) S.emplace_back(u, v);
            }
        }
        for (auto [u, v] : S) {
            int lca = postDomLCA(u, v);
            int cur = v;
            while (cur != lca && cur >= 0) {
                cdgSucc[u].push_back(cur);
                cur = postDomParent[cur];
            }
            if (u == lca) cdgSucc[u].push_back(lca);
        }
        std::vector<char> hasPred(n, 0);
        for (int u = 0; u < n; ++u) {
            for (int v : cdgSucc[u]) hasPred[v] = 1;
        }
        for (int node = 0; node < n; ++node) {
            if (node == 0) continue;
            if (!hasPred[node]) {
                if (nodes[node].kind != SliceNodeKind::CloneEvent) {
                    cdgSucc[0].push_back(node);
                    hasPred[node] = 1;
                }
            }
        }
        for (int u = 0; u < n; ++u) {
            sortUnique(cdgSucc[u]);
            for (int v : cdgSucc[u]) pdgSucc[u].push_back(v);
        }
    }

    void buildDDG() {
        int n = static_cast<int>(nodes.size());
        int keyCount = static_cast<int>(keyText_.size());

        // Global CFG SCCs once; components are numbered source-first, so
        // propagation across the condensation DAG is a single ordered pass.
        std::vector<int> gComp(n, -1);
        std::vector<std::vector<int>> gCompNodes;
        {
            std::vector<char> vis(n, 0);
            std::vector<int> order;
            order.reserve(n);
            std::vector<int> stNode;
            std::vector<int> stNext;
            stNode.reserve(n);
            stNext.reserve(n);
            for (int s = 0; s < n; ++s) {
                if (vis[s]) continue;
                vis[s] = 1;
                stNode.push_back(s);
                stNext.push_back(0);
                while (!stNode.empty()) {
                    int v = stNode.back();
                    int& idx = stNext.back();
                    if (idx < static_cast<int>(succ[v].size())) {
                        int w = succ[v][idx++];
                        if (!vis[w]) {
                            vis[w] = 1;
                            stNode.push_back(w);
                            stNext.push_back(0);
                        }
                    } else {
                        order.push_back(v);
                        stNode.pop_back();
                        stNext.pop_back();
                    }
                }
            }
            int compCount = 0;
            for (int oi = n - 1; oi >= 0; --oi) {
                int s = order[oi];
                if (gComp[s] != -1) continue;
                gCompNodes.emplace_back();
                gComp[s] = compCount;
                stNode.push_back(s);
                stNext.push_back(0);
                while (!stNode.empty()) {
                    int v = stNode.back();
                    int& idx = stNext.back();
                    if (idx < static_cast<int>(pred[v].size())) {
                        int w = pred[v][idx++];
                        if (gComp[w] == -1) {
                            gComp[w] = compCount;
                            stNode.push_back(w);
                            stNext.push_back(0);
                        }
                    } else {
                        gCompNodes.back().push_back(v);
                        stNode.pop_back();
                        stNext.pop_back();
                    }
                }
                ++compCount;
            }
        }
        int globalComps = static_cast<int>(gCompNodes.size());
        std::vector<std::vector<std::pair<int, int>>> gCompOutEdges(globalComps);
        for (int u = 0; u < n; ++u) {
            int cu = gComp[u];
            for (int v : succ[u]) {
                if (gComp[v] != cu) gCompOutEdges[cu].emplace_back(u, v);
            }
        }
        std::vector<int> intOutStart(n + 1, 0), intInStart(n + 1, 0);
        for (int u = 0; u < n; ++u) {
            int cu = gComp[u];
            int cntOut = 0, cntIn = 0;
            for (int v : succ[u]) {
                if (gComp[v] == cu) ++cntOut;
            }
            for (int v : pred[u]) {
                if (gComp[v] == cu) ++cntIn;
            }
            intOutStart[u + 1] = cntOut;
            intInStart[u + 1] = cntIn;
        }
        for (int u = 0; u < n; ++u) {
            intOutStart[u + 1] += intOutStart[u];
            intInStart[u + 1] += intInStart[u];
        }
        std::vector<int> intOutAdj(intOutStart[n]), intInAdj(intInStart[n]);
        std::vector<int> fillOut = intOutStart, fillIn = intInStart;
        for (int u = 0; u < n; ++u) {
            int cu = gComp[u];
            for (int v : succ[u]) {
                if (gComp[v] == cu) intOutAdj[fillOut[u]++] = v;
            }
            for (int v : pred[u]) {
                if (gComp[v] == cu) intInAdj[fillIn[u]++] = v;
            }
        }

        // Reaching definitions per defineable key.  For a fixed key, defining
        // statements emit only their own fact and non-defining statements pass
        // facts through.  Non-def global SCCs are pass-through supernodes; only
        // global SCCs that contain a definition of the key are split into local
        // SCCs of their non-defining nodes.
        std::vector<std::vector<int>> keyDefNodes(keyCount), keyUseNodes(keyCount);
        for (int i = 0; i < n; ++i) {
            for (int k : nodes[i].defs) keyDefNodes[k].push_back(i);
            for (int k : nodes[i].uses) keyUseNodes[k].push_back(i);
        }
        std::vector<int> defIndex(n, -1);
        std::vector<char> compHasDef(globalComps, 0);
        std::vector<uint64_t> compBits, pendingNode, nodeIn, defIn, localBits;
        std::vector<int> pendingStamp(n, 0);
        int keyStamp = 0;
        std::vector<int> locComp(n, -1), locMark(n, 0), locNext(n, -1), locHead;
        std::vector<int> order, stNode;
        std::vector<int> stNext;
        order.reserve(n);
        stNode.reserve(n);
        stNext.reserve(n);
        int markStamp = 0;
        for (int k = 0; k < keyCount; ++k) {
            const std::vector<int>& defs = keyDefNodes[k];
            const std::vector<int>& uses = keyUseNodes[k];
            if (defs.empty() || uses.empty()) continue;
            int m = static_cast<int>(defs.size());
            int wk = (m + 63) / 64;
            for (int j = 0; j < m; ++j) {
                int d = defs[j];
                defIndex[d] = j;
                compHasDef[gComp[d]] = 1;
            }
            ++keyStamp;
            compBits.assign(static_cast<size_t>(globalComps) * wk, 0);
            if (pendingNode.size() < static_cast<size_t>(n) * wk)
                pendingNode.resize(static_cast<size_t>(n) * wk);
            nodeIn.resize(static_cast<size_t>(n) * wk);
            defIn.assign(static_cast<size_t>(m) * wk, 0);

            auto ensurePending = [&](int target) {
                if (pendingStamp[target] != keyStamp) {
                    pendingStamp[target] = keyStamp;
                    uint64_t* dst =
                        pendingNode.data() + static_cast<size_t>(target) * wk;
                    for (int w = 0; w < wk; ++w) dst[w] = 0;
                }
                return pendingNode.data() + static_cast<size_t>(target) * wk;
            };
            auto addBitsToTarget = [&](int target, const uint64_t* bits) {
                int gc = gComp[target];
                uint64_t* dst;
                if (compHasDef[gc]) {
                    dst = ensurePending(target);
                } else {
                    dst = compBits.data() + static_cast<size_t>(gc) * wk;
                }
                for (int w = 0; w < wk; ++w) dst[w] |= bits[w];
            };
            auto addBitToTarget = [&](int j, int target) {
                int gc = gComp[target];
                uint64_t* dst;
                if (compHasDef[gc]) {
                    dst = ensurePending(target);
                } else {
                    dst = compBits.data() + static_cast<size_t>(gc) * wk;
                }
                dst[j >> 6] |= 1ULL << (j & 63);
            };

            for (int gc = 0; gc < globalComps; ++gc) {
                if (!compHasDef[gc]) {
                    uint64_t* bits = compBits.data() + static_cast<size_t>(gc) * wk;
                    bool any = false;
                    for (int w = 0; w < wk; ++w) {
                        if (bits[w] != 0) {
                            any = true;
                            break;
                        }
                    }
                    if (!any) continue;
                    for (auto [u, v] : gCompOutEdges[gc]) {
                        (void)u;
                        addBitsToTarget(v, bits);
                    }
                    continue;
                }

                // Local SCCs of non-defining nodes inside this global SCC.
                const std::vector<int>& gnodes = gCompNodes[gc];
                ++markStamp;
                order.clear();
                for (int s : gnodes) {
                    if (defIndex[s] >= 0 || locMark[s] == markStamp) continue;
                    locMark[s] = markStamp;
                    stNode.push_back(s);
                    stNext.push_back(intOutStart[s]);
                    while (!stNode.empty()) {
                        int v = stNode.back();
                        int& idx = stNext.back();
                        if (idx < intOutStart[v + 1]) {
                            int w = intOutAdj[idx++];
                            if (defIndex[w] < 0 && locMark[w] != markStamp) {
                                locMark[w] = markStamp;
                                stNode.push_back(w);
                                stNext.push_back(intOutStart[w]);
                            }
                        } else {
                            order.push_back(v);
                            stNode.pop_back();
                            stNext.pop_back();
                        }
                    }
                }
                ++markStamp;
                int localComps = 0;
                for (int oi = static_cast<int>(order.size()) - 1; oi >= 0; --oi) {
                    int s = order[oi];
                    if (locMark[s] == markStamp) continue;
                    locMark[s] = markStamp;
                    locComp[s] = localComps;
                    stNode.push_back(s);
                    stNext.push_back(intInStart[s]);
                    while (!stNode.empty()) {
                        int v = stNode.back();
                        int& idx = stNext.back();
                        if (idx < intInStart[v + 1]) {
                            int w = intInAdj[idx++];
                            if (defIndex[w] < 0 && locMark[w] != markStamp) {
                                locMark[w] = markStamp;
                                locComp[w] = localComps;
                                stNode.push_back(w);
                                stNext.push_back(intInStart[w]);
                            }
                        } else {
                            stNode.pop_back();
                            stNext.pop_back();
                        }
                    }
                    ++localComps;
                }
                localBits.assign(static_cast<size_t>(localComps) * wk, 0);
                locHead.assign(localComps, -1);

                // Seed incoming facts, def emissions, and local component lists.
                for (int v : gnodes) {
                    bool hasPend = pendingStamp[v] == keyStamp;
                    const uint64_t* pend = hasPend
                        ? pendingNode.data() + static_cast<size_t>(v) * wk
                        : nullptr;
                    int dv = defIndex[v];
                    if (dv >= 0) {
                        if (hasPend) {
                            uint64_t* dst =
                                defIn.data() + static_cast<size_t>(dv) * wk;
                            for (int w = 0; w < wk; ++w) dst[w] |= pend[w];
                        }
                        int word = dv >> 6;
                        uint64_t bit = 1ULL << (dv & 63);
                        for (int ei = intOutStart[v]; ei < intOutStart[v + 1]; ++ei) {
                            int to = intOutAdj[ei];
                            int dt = defIndex[to];
                            if (dt >= 0) {
                                defIn[static_cast<size_t>(dt) * wk + word] |= bit;
                            } else {
                                localBits[static_cast<size_t>(locComp[to]) * wk + word] |=
                                    bit;
                            }
                        }
                    } else {
                        int lc = locComp[v];
                        if (hasPend) {
                            uint64_t* dst =
                                localBits.data() + static_cast<size_t>(lc) * wk;
                            for (int w = 0; w < wk; ++w) dst[w] |= pend[w];
                        }
                        locNext[v] = locHead[lc];
                        locHead[lc] = v;
                    }
                }

                // Propagate local component facts in topological order.
                for (int lc = 0; lc < localComps; ++lc) {
                    const uint64_t* src =
                        localBits.data() + static_cast<size_t>(lc) * wk;
                    bool any = false;
                    for (int w = 0; w < wk; ++w) {
                        if (src[w] != 0) {
                            any = true;
                            break;
                        }
                    }
                    if (!any) continue;
                    for (int u = locHead[lc]; u != -1; u = locNext[u]) {
                        for (int ei = intOutStart[u]; ei < intOutStart[u + 1]; ++ei) {
                            int to = intOutAdj[ei];
                            int dt = defIndex[to];
                            if (dt >= 0) {
                                uint64_t* dst =
                                    defIn.data() + static_cast<size_t>(dt) * wk;
                                for (int w = 0; w < wk; ++w) dst[w] |= src[w];
                            } else {
                                int lct = locComp[to];
                                if (lct != lc) {
                                    uint64_t* dst =
                                        localBits.data() +
                                        static_cast<size_t>(lct) * wk;
                                    for (int w = 0; w < wk; ++w) dst[w] |= src[w];
                                }
                            }
                        }
                    }
                }

                // Store inFacts for use nodes inside this global SCC.
                for (int v : gnodes) {
                    const uint64_t* src;
                    int dv = defIndex[v];
                    if (dv >= 0) {
                        src = defIn.data() + static_cast<size_t>(dv) * wk;
                    } else {
                        src = localBits.data() + static_cast<size_t>(locComp[v]) * wk;
                    }
                    uint64_t* dst = nodeIn.data() + static_cast<size_t>(v) * wk;
                    for (int w = 0; w < wk; ++w) dst[w] = src[w];
                }

                // Propagate outgoing cross-component edges.
                for (auto [u, v] : gCompOutEdges[gc]) {
                    int du = defIndex[u];
                    if (du >= 0) {
                        addBitToTarget(du, v);
                    } else {
                        const uint64_t* src =
                            localBits.data() + static_cast<size_t>(locComp[u]) * wk;
                        addBitsToTarget(v, src);
                    }
                }
            }

            for (int u : uses) {
                int gc = gComp[u];
                const uint64_t* inU;
                if (compHasDef[gc]) {
                    inU = nodeIn.data() + static_cast<size_t>(u) * wk;
                } else {
                    inU = compBits.data() + static_cast<size_t>(gc) * wk;
                }
                for (int w = 0; w < wk; ++w) {
                    uint64_t bits = inU[w];
                    while (bits != 0) {
                        int b = std::countr_zero(bits);
                        int j = w * 64 + b;
                        if (j < m) pdgSucc[defs[j]].push_back(u);
                        bits &= bits - 1;
                    }
                }
            }
            for (int d : defs) {
                defIndex[d] = -1;
                compHasDef[gComp[d]] = 0;
            }
        }

        // Time dependence edges: all nodes reachable from a timed statement via
        // one or more CFG edges observe its delay.
        static const std::unordered_set<std::string> timedOps = {
            "control_wait", "looks_sayforsecs", "looks_thinkforsecs",
            "sound_playuntildone", "event_broadcastandwait", "motion_glideto",
            "motion_glidesecstoxy", "sensing_askandwait"
        };
        std::vector<int> seen(n, 0);
        int stamp = 0;
        std::vector<int> q;
        q.reserve(n);
        for (int src = 0; src < n; ++src) {
            if (nodes[src].kind != SliceNodeKind::Stmt || !nodes[src].block) continue;
            if (!timedOps.count(nodes[src].block->opcode)) continue;
            ++stamp;
            q.clear();
            for (int s : succ[src]) {
                if (seen[s] != stamp) {
                    seen[s] = stamp;
                    q.push_back(s);
                }
            }
            for (size_t qi = 0; qi < q.size(); ++qi) {
                int x = q[qi];
                for (int y : succ[x]) {
                    if (seen[y] != stamp) {
                        seen[y] = stamp;
                        q.push_back(y);
                    }
                }
            }
            pdgSucc[src].reserve(pdgSucc[src].size() + q.size());
            pdgSucc[src].insert(pdgSucc[src].end(), q.begin(), q.end());
        }
    }

    void buildPDG() {
        computeDefsUses();
        int n = static_cast<int>(nodes.size());
        pdgSucc.assign(n, {});
        buildCDG();
        buildDDG();
        // Linear dedup (order is irrelevant for reachability queries) and
        // reverse adjacency with exact capacities.
        std::vector<int> seenEdge(n, 0);
        int edgeStamp = 0;
        for (int u = 0; u < n; ++u) {
            ++edgeStamp;
            std::vector<int>& adj = pdgSucc[u];
            size_t write = 0;
            for (size_t i = 0; i < adj.size(); ++i) {
                int v = adj[i];
                if (seenEdge[v] != edgeStamp) {
                    seenEdge[v] = edgeStamp;
                    adj[write++] = v;
                }
            }
            adj.resize(write);
        }
        pdgPred.assign(n, {});
        std::vector<int> predCount(n, 0);
        for (int u = 0; u < n; ++u) {
            for (int v : pdgSucc[u]) ++predCount[v];
        }
        for (int v = 0; v < n; ++v) pdgPred[v].reserve(predCount[v]);
        for (int u = 0; u < n; ++u) {
            for (int v : pdgSucc[u]) pdgPred[v].push_back(u);
        }

        // Compute statement numbering and statement first nodes.
        nodeStmtId_.assign(n, -1);
        stmtFirstNode_.assign(stmtKeyCount_, -1);
        int num = 0;
        for (int i = 0; i < n; ++i) {
            if (!nodes[i].astIsStmt()) continue;
            int sid = nodes[i].stmtKeyId;
            nodeStmtId_[i] = sid;
            if (stmtFirstNode_[sid] < 0) stmtFirstNode_[sid] = i;
            ++num;
        }
        scriptLength_ = num;
    }

    static bool bitsEmpty(const std::vector<uint64_t>& bits) {
        for (uint64_t w : bits) {
            if (w != 0) return false;
        }
        return true;
    }

    static bool bitsEmptyPtr(const uint64_t* bits, int words) {
        for (int w = 0; w < words; ++w) {
            if (bits[w] != 0) return false;
        }
        return true;
    }

    static int firstSetBit(const std::vector<uint64_t>& bits) {
        for (size_t i = 0; i < bits.size(); ++i) {
            if (bits[i] != 0)
                return static_cast<int>(i * 64) + std::countr_zero(bits[i]);
        }
        return -1;
    }

    static int lastSetBit(const std::vector<uint64_t>& bits) {
        for (size_t i = bits.size(); i-- > 0;) {
            if (bits[i] != 0)
                return static_cast<int>(i * 64) + 63 - std::countl_zero(bits[i]);
        }
        return -1;
    }

    void buildSliceReachability(int words) {
        int n = static_cast<int>(nodes.size());
        // Kosaraju SCCs: first pass postorder on forward PDG.
        std::vector<char> vis(n, 0);
        std::vector<int> order;
        order.reserve(n);
        std::vector<int> stNode;
        std::vector<size_t> stNext;
        stNode.reserve(n);
        stNext.reserve(n);
        for (int s = 0; s < n; ++s) {
            if (vis[s]) continue;
            vis[s] = 1;
            stNode.push_back(s);
            stNext.push_back(0);
            while (!stNode.empty()) {
                int v = stNode.back();
                size_t& idx = stNext.back();
                if (idx < pdgSucc[v].size()) {
                    int w = pdgSucc[v][idx++];
                    if (!vis[w]) {
                        vis[w] = 1;
                        stNode.push_back(w);
                        stNext.push_back(0);
                    }
                } else {
                    order.push_back(v);
                    stNode.pop_back();
                    stNext.pop_back();
                }
            }
        }
        // Second pass on reversed PDG in decreasing finish order.
        nodeComp_.assign(n, -1);
        int compCount = 0;
        for (int oi = n - 1; oi >= 0; --oi) {
            int s = order[oi];
            if (nodeComp_[s] != -1) continue;
            nodeComp_[s] = compCount;
            stNode.push_back(s);
            stNext.push_back(0);
            while (!stNode.empty()) {
                int v = stNode.back();
                size_t& idx = stNext.back();
                if (idx < pdgPred[v].size()) {
                    int w = pdgPred[v][idx++];
                    if (nodeComp_[w] == -1) {
                        nodeComp_[w] = compCount;
                        stNode.push_back(w);
                        stNext.push_back(0);
                    }
                } else {
                    stNode.pop_back();
                    stNext.pop_back();
                }
            }
            ++compCount;
        }

        std::vector<std::vector<int>> compSucc(compCount), compPred(compCount);
        std::vector<int> seenTarget(compCount, -1);
        for (int u = 0; u < n; ++u) {
            int cu = nodeComp_[u];
            for (int v : pdgSucc[u]) {
                int cv = nodeComp_[v];
                if (cu != cv && seenTarget[cv] != cu) {
                    seenTarget[cv] = cu;
                    compSucc[cu].push_back(cv);
                    compPred[cv].push_back(cu);
                }
            }
        }

        size_t total = static_cast<size_t>(compCount) * words;
        reachFwd_.assign(total, 0);
        reachBack_.assign(total, 0);
        for (int v = 0; v < n; ++v) {
            int sid = nodeStmtId_[v];
            if (sid < 0) continue;
            int c = nodeComp_[v];
            size_t off = static_cast<size_t>(c) * words + static_cast<size_t>(sid >> 6);
            uint64_t bit = 1ULL << (sid & 63);
            reachFwd_[off] |= bit;
            reachBack_[off] |= bit;
        }
        for (int c = compCount - 1; c >= 0; --c) {
            uint64_t* dst = reachFwd_.data() + static_cast<size_t>(c) * words;
            for (int d : compSucc[c]) {
                const uint64_t* src =
                    reachFwd_.data() + static_cast<size_t>(d) * words;
                for (int w = 0; w < words; ++w) dst[w] |= src[w];
            }
        }
        for (int c = 0; c < compCount; ++c) {
            uint64_t* dst = reachBack_.data() + static_cast<size_t>(c) * words;
            for (int p : compPred[c]) {
                const uint64_t* src =
                    reachBack_.data() + static_cast<size_t>(p) * words;
                for (int w = 0; w < words; ++w) dst[w] |= src[w];
            }
        }
    }

    const uint64_t* statementSliceBits(int stmtId, bool backward, int words) const {
        int c = nodeComp_[stmtFirstNode_[stmtId]];
        const std::vector<uint64_t>& reach = backward ? reachBack_ : reachFwd_;
        return reach.data() + static_cast<size_t>(c) * words;
    }

    void computeSlices() {
        int n = static_cast<int>(nodes.size());
        int stmtCount = static_cast<int>(stmtFirstNode_.size());
        int words = (stmtCount + 63) / 64;
        if (words > 0) buildSliceReachability(words);

        int keyCount = static_cast<int>(keyText_.size());
        std::vector<char> isDefineable(keyCount, 0);
        for (const auto& node : nodes) {
            for (int k : node.defs) isDefineable[k] = 1;
            for (int k : node.uses) isDefineable[k] = 1;
        }
        std::vector<int> defineableIds;
        defineableIds.reserve(keyCount);
        for (int k = 0; k < keyCount; ++k) {
            if (isDefineable[k]) defineableIds.push_back(k);
        }
        std::sort(defineableIds.begin(), defineableIds.end(),
                  [&](int a, int b) { return keyText_[a] < keyText_[b]; });
        profileCount_ = static_cast<int>(defineableIds.size());
        sliceSizes_.clear();
        sliceSizes_.reserve(defineableIds.size());

        std::vector<std::vector<uint64_t>> refMasks(keyCount), defMasks(keyCount);
        if (words > 0) {
            for (int i = 0; i < n; ++i) {
                int sid = nodeStmtId_[i];
                if (sid < 0) continue;
                for (int k : nodes[i].uses) {
                    std::vector<uint64_t>& mask = refMasks[k];
                    if (mask.empty()) mask.assign(words, 0);
                    mask[sid >> 6] |= 1ULL << (sid & 63);
                }
                for (int k : nodes[i].defs) {
                    std::vector<uint64_t>& mask = defMasks[k];
                    if (mask.empty()) mask.assign(words, 0);
                    mask[sid >> 6] |= 1ULL << (sid & 63);
                }
            }
        }

        std::vector<uint64_t> ref(words), def(words), slice(words), unionDR(words);
        std::vector<uint64_t> interBuf(words), unionSlice(words);
        const std::vector<uint64_t> emptyBits(words, 0);
        std::vector<uint64_t> globalInter(words, 0);
        bool firstSlice = true;

        for (int kid : defineableIds) {
            if (words > 0) {
                if (refMasks[kid].empty())
                    std::fill(ref.begin(), ref.end(), 0ULL);
                else
                    ref = refMasks[kid];
                if (defMasks[kid].empty())
                    std::fill(def.begin(), def.end(), 0ULL);
                else
                    def = defMasks[kid];
            }
            std::fill(slice.begin(), slice.end(), 0ULL);

            while (!bitsEmpty(ref) || !bitsEmpty(def)) {
                int bwCrit = lastSetBit(ref);
                const uint64_t* bw = emptyBits.data();
                if (bwCrit >= 0) bw = statementSliceBits(bwCrit, true, words);
                bool bwEmpty = bitsEmptyPtr(bw, words);
                for (int w = 0; w < words; ++w) unionDR[w] = ref[w] | def[w];
                int fwCrit = -1;
                if (bwEmpty) {
                    fwCrit = firstSetBit(unionDR);
                } else {
                    for (int w = 0; w < words; ++w) interBuf[w] = unionDR[w] & bw[w];
                    fwCrit = firstSetBit(interBuf);
                }
                const uint64_t* fw = emptyBits.data();
                if (fwCrit >= 0) fw = statementSliceBits(fwCrit, false, words);
                for (int w = 0; w < words; ++w) unionSlice[w] = bw[w] | fw[w];
                for (int w = 0; w < words; ++w) {
                    ref[w] &= ~unionSlice[w];
                    def[w] &= ~unionSlice[w];
                    slice[w] |= unionSlice[w];
                }
                if (bitsEmpty(unionSlice)) {
                    if (bwCrit >= 0) ref[bwCrit >> 6] &= ~(1ULL << (bwCrit & 63));
                    else if (fwCrit >= 0) def[fwCrit >> 6] &= ~(1ULL << (fwCrit & 63));
                }
            }
            size_t sz = 0;
            for (int w = 0; w < words; ++w) sz += static_cast<size_t>(std::popcount(slice[w]));
            sliceSizes_.push_back(sz);
            if (firstSlice) {
                globalInter = slice;
                firstSlice = false;
            } else {
                for (int w = 0; w < words; ++w) globalInter[w] &= slice[w];
            }
        }
        intersectionSize_ = 0;
        for (int w = 0; w < words; ++w) {
            intersectionSize_ += static_cast<size_t>(std::popcount(globalInter[w]));
        }
    }
};

namespace {

uint64_t sliceProgramFingerprint(const Program& p) {
    uint64_t h = 1469598103934665603ULL;
    auto mixU64 = [&](uint64_t x) {
        h ^= x;
        h *= 1099511628211ULL;
        h ^= h >> 29;
    };
    auto mixStr = [&](const std::string& s) {
        mixU64(s.size());
        const char* data = s.data();
        size_t len = s.size();
        size_t i = 0;
        for (; i + 8 <= len; i += 8) {
            uint64_t w;
            std::memcpy(&w, data + i, 8);
            mixU64(w);
        }
        for (; i < len; ++i) mixU64(static_cast<unsigned char>(data[i]));
    };
    mixStr(p.name);
    mixU64(p.targets.size());
    mixU64(p.extensions.size());
    for (const std::string& ext : p.extensions) mixStr(ext);
    for (const Target& t : p.targets) {
        mixStr(t.name);
        mixU64(t.isStage ? 1 : 0);
        mixU64(t.variables.size());
        for (const auto& [id, v] : t.variables) {
            mixStr(id);
            mixStr(v.name);
        }
        mixU64(t.lists.size());
        for (const auto& [id, l] : t.lists) {
            mixStr(id);
            mixStr(l.name);
        }
        mixU64(t.procedures.size());
        for (const ProcedureInfo& pi : t.procedures) {
            mixStr(pi.defBlockId);
            mixStr(pi.protoBlockId);
            mixStr(pi.proccode);
            mixStr(pi.bodyFirstBlockId);
            mixU64(pi.warp ? 1 : 0);
            mixU64(pi.argIds.size());
            for (const std::string& x : pi.argIds) mixStr(x);
            mixU64(pi.argNames.size());
            for (const std::string& x : pi.argNames) mixStr(x);
            mixU64(pi.argDefaults.size());
            for (const std::string& x : pi.argDefaults) mixStr(x);
        }
        mixU64(t.scripts.size());
        for (const std::string& sid : t.scripts) mixStr(sid);
        mixU64(t.blocks.size());
        for (const auto& [id, b] : t.blocks) {
            mixStr(id);
            mixStr(b.opcode);
            mixStr(b.next);
            mixU64(b.shadow ? 1 : 0);
            mixU64(b.hasMutation ? 1 : 0);
            mixStr(b.mutation.proccode);
            mixU64(b.mutation.warp ? 1 : 0);
            mixU64(b.inputs.size());
            for (const auto& [k, in] : b.inputs) {
                mixStr(k);
                mixStr(in.blockId);
                mixU64(static_cast<uint64_t>(in.literalType));
                mixStr(in.literalValue);
                mixStr(in.literalId);
                mixU64((in.isLiteral ? 1U : 0U) | (in.hasObscuredShadow ? 2U : 0U));
                mixU64(static_cast<uint64_t>(in.shadowType));
            }
            mixU64(b.fields.size());
            for (const auto& [k, f] : b.fields) {
                mixStr(k);
                mixStr(f.value);
                mixStr(f.id);
            }
        }
    }
    return h;
}

const SliceAnalyzer& cachedSliceAnalyzer(const Program& p) {
    struct Cache {
        const Program* program = nullptr;
        uint64_t fingerprint = 0;
        std::unique_ptr<SliceAnalyzer> analyzer;
    };
    thread_local Cache cache;
    uint64_t fp = sliceProgramFingerprint(p);
    if (!cache.analyzer || cache.program != &p || cache.fingerprint != fp) {
        cache.analyzer = std::make_unique<SliceAnalyzer>(p);
        cache.program = &p;
        cache.fingerprint = fp;
    }
    return *cache.analyzer;
}

} // namespace

double metricSliceCoverage(const Program& p) {
    return cachedSliceAnalyzer(p).coverage();
}

double metricSliceOverlap(const Program& p) {
    return cachedSliceAnalyzer(p).overlap();
}

double metricSliceTightness(const Program& p) {
    return cachedSliceAnalyzer(p).tightness();
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

template <typename F>
class FnMetric final : public MetricExtractor {
public:
    FnMetric(std::string n, F f) : name_(std::move(n)), fn_(std::move(f)) {}
    std::string name() const override { return name_; }
    double calculate(const Program& program) const override { return fn_(program); }
private:
    std::string name_;
    F fn_;
};

template <typename F>
std::unique_ptr<MetricExtractor> makeMetric(const char* name, F fn) {
    return std::make_unique<FnMetric<F>>(std::string(name), std::move(fn));
}

} // namespace

void registerMetricsPart3(MetricList& out) {
    out.push_back(makeMetric("motion_block_count", metricMotionBlockCount));
    out.push_back(makeMetric("music_block_count", metricMusicBlockCount));
    out.push_back(makeMetric("my_blocks_block_count", metricMyBlocksBlockCount));
    out.push_back(makeMetric("operators_block_count", metricOperatorsBlockCount));
    out.push_back(makeMetric("pen_block_count", metricPenBlockCount));
    out.push_back(makeMetric("procedure_count", metricProcedureCount));
    out.push_back(makeMetric("using_pen", metricProgramUsingPen));
    out.push_back(makeMetric("say_hello_block_count", metricSayHelloBlockCount));
    out.push_back(makeMetric("script_count", metricScriptCount));
    out.push_back(makeMetric("sensing_block_count", metricSensingBlockCount));
    out.push_back(makeMetric("slice_coverage", metricSliceCoverage));
    out.push_back(makeMetric("slice_overlap", metricSliceOverlap));
    out.push_back(makeMetric("slice_tightness", metricSliceTightness));
    out.push_back(makeMetric("sound_block_count", metricSoundBlockCount));
    out.push_back(makeMetric("sprite_count", metricSpriteCount));
    out.push_back(makeMetric("statement_count", metricStatementCount));
    out.push_back(makeMetric("text_to_speech_block_count", metricTextToSpeechBlockCount));
    out.push_back(makeMetric("token_entropy", metricTokenEntropy));
    out.push_back(makeMetric("translate_block_count", metricTranslateBlockCount));
    out.push_back(makeMetric("undefined_block_count", metricUndefinedBlockCount));
    out.push_back(makeMetric("variable_count", metricVariableCount));
    out.push_back(makeMetric("variables_block_count_only_direct_variable", metricVariableUseCount));
    out.push_back(makeMetric("variables_block_count", metricVariablesBlockCount));
    out.push_back(makeMetric("weighted_method_count", metricWeightedMethodCount));
    out.push_back(makeMetric("weighted_method_count_strict", metricWeightedMethodCountStrict));
}

} // namespace xyo::lint
