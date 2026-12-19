// xyo-mir: HostOp カタログ実装（Rust `src/ir/host_ops.rs` の移植）。
#include "xyo_mir/host_ops.hpp"

#include <array>
#include <string>

namespace xyo::mir {

namespace {

// 列挙順と必ず一致させる（kNames[i] は HostOp(i) の名前）。
const std::array<const char*, 90> kNames = {{
    // Motion (18)
    "motion.move_steps", "motion.turn_right", "motion.turn_left", "motion.goto",
    "motion.goto_xy", "motion.glide_to", "motion.glide_secs_to_xy",
    "motion.point_in_direction", "motion.point_towards", "motion.change_x_by",
    "motion.set_x", "motion.change_y_by", "motion.set_y", "motion.if_on_edge_bounce",
    "motion.set_rotation_style", "motion.x_position", "motion.y_position",
    "motion.direction",
    // Looks (21)
    "looks.say", "looks.say_for_secs", "looks.think", "looks.think_for_secs",
    "looks.switch_costume_to", "looks.next_costume", "looks.switch_backdrop_to",
    "looks.switch_backdrop_to_and_wait", "looks.next_backdrop", "looks.change_size_by",
    "looks.set_size_to", "looks.change_effect_by", "looks.set_effect_to",
    "looks.clear_graphic_effects", "looks.show", "looks.hide", "looks.goto_front_back",
    "looks.go_forward_backward_layers", "looks.costume_number_name",
    "looks.backdrop_number_name", "looks.size",
    // Sound (9)
    "sound.play", "sound.play_until_done", "sound.stop_all_sounds",
    "sound.change_effect_by", "sound.set_effect_to", "sound.clear_effects",
    "sound.change_volume_by", "sound.set_volume_to", "sound.volume",
    // Event (2)
    "event.broadcast", "event.broadcast_and_wait",
    // Control (4)
    "control.create_clone_of", "control.get_counter", "control.incr_counter",
    "control.clear_counter",
    // Sensing (19)
    "sensing.touching_object", "sensing.touching_color",
    "sensing.color_is_touching_color", "sensing.distance_to", "sensing.ask_and_wait",
    "sensing.answer", "sensing.key_pressed", "sensing.mouse_down", "sensing.mouse_x",
    "sensing.mouse_y", "sensing.set_drag_mode", "sensing.loudness", "sensing.loud",
    "sensing.timer", "sensing.reset_timer", "sensing.of", "sensing.current",
    "sensing.days_since_2000", "sensing.username",
    // Data (4)
    "data.show_variable", "data.hide_variable", "data.show_list", "data.hide_list",
    // Pen (13)
    "pen.clear", "pen.stamp", "pen.down", "pen.up", "pen.set_color_to_color",
    "pen.change_color_param_by", "pen.set_color_param_to", "pen.change_size_by",
    "pen.set_size_to", "pen.set_hue_legacy", "pen.change_hue_legacy",
    "pen.set_shade_legacy", "pen.change_shade_legacy",
}};

const std::array<std::string, 90>& serdeNames() {
    static const std::array<std::string, 90> names = [] {
        std::array<std::string, 90> out;
        for (size_t i = 0; i < kNames.size(); ++i) {
            std::string s = kNames[i];
            for (char& c : s) {
                if (c == '.') c = '_';
            }
            out[i] = std::move(s);
        }
        // serde rename_all="snake_case" の実際の出力に合わせた例外
        // （Rust 側で全 90 種を検証済み: XY は x_y、数字は直前の単語に付く）。
        out[static_cast<size_t>(HostOp::MotionGotoXY)] = "motion_goto_x_y";
        out[static_cast<size_t>(HostOp::MotionGlideSecsToXY)] = "motion_glide_secs_to_x_y";
        out[static_cast<size_t>(HostOp::SensingDaysSince2000)] = "sensing_days_since2000";
        return out;
    }();
    return names;
}

} // namespace

const char* hostOpName(HostOp op) {
    const auto idx = static_cast<size_t>(op);
    if (idx >= kNames.size()) return "";
    return kNames[idx];
}

const char* hostOpSerdeName(HostOp op) {
    const auto idx = static_cast<size_t>(op);
    if (idx >= serdeNames().size()) return "";
    return serdeNames()[idx].c_str();
}

std::optional<HostOp> hostOpFromName(std::string_view name) {
    for (size_t i = 0; i < kNames.size(); ++i) {
        if (name == kNames[i] || name == serdeNames()[i]) {
            return static_cast<HostOp>(i);
        }
    }
    return std::nullopt;
}

std::optional<std::pair<ValType, TypeMask>> hostOpResultType(HostOp op) {
    switch (op) {
        case HostOp::MotionXPosition:
        case HostOp::MotionYPosition:
        case HostOp::MotionDirection:
        case HostOp::LooksSize:
        case HostOp::SoundVolume:
        case HostOp::ControlGetCounter:
        case HostOp::SensingDistanceTo:
        case HostOp::SensingMouseX:
        case HostOp::SensingMouseY:
        case HostOp::SensingLoudness:
        case HostOp::SensingTimer:
        case HostOp::SensingCurrent:
        case HostOp::SensingDaysSince2000:
            return std::pair<ValType, TypeMask>(ValType::F64, TypeMask::NUMBER_REAL);
        case HostOp::SensingTouchingObject:
        case HostOp::SensingTouchingColor:
        case HostOp::SensingColorIsTouchingColor:
        case HostOp::SensingKeyPressed:
        case HostOp::SensingMouseDown:
        case HostOp::SensingLoud:
            return std::pair<ValType, TypeMask>(ValType::Bool, TypeMask::BOOLEAN);
        case HostOp::SensingAnswer:
        case HostOp::SensingUsername:
            return std::pair<ValType, TypeMask>(ValType::Str, TypeMask::STRING);
        case HostOp::LooksCostumeNumberName:
        case HostOp::LooksBackdropNumberName:
        case HostOp::SensingOf:
            return std::pair<ValType, TypeMask>(ValType::Any, TypeMask::ANY);
        default:
            return std::nullopt;
    }
}

bool hostOpMayYield(HostOp op) {
    switch (op) {
        case HostOp::MotionGlideTo:
        case HostOp::MotionGlideSecsToXY:
        case HostOp::LooksSayForSecs:
        case HostOp::LooksThinkForSecs:
        case HostOp::LooksSwitchBackdropToAndWait:
        case HostOp::SoundPlayUntilDone:
        case HostOp::EventBroadcastAndWait:
        case HostOp::SensingAskAndWait:
            return true;
        default:
            return false;
    }
}

EffectMask hostOpEffects(HostOp op) {
    switch (op) {
        case HostOp::MotionXPosition:
        case HostOp::MotionYPosition:
        case HostOp::MotionDirection:
        case HostOp::LooksCostumeNumberName:
        case HostOp::LooksBackdropNumberName:
        case HostOp::LooksSize:
        case HostOp::SoundVolume:
        case HostOp::ControlGetCounter:
        case HostOp::SensingTouchingObject:
        case HostOp::SensingTouchingColor:
        case HostOp::SensingColorIsTouchingColor:
        case HostOp::SensingDistanceTo:
        case HostOp::SensingAnswer:
        case HostOp::SensingKeyPressed:
        case HostOp::SensingMouseDown:
        case HostOp::SensingMouseX:
        case HostOp::SensingMouseY:
        case HostOp::SensingLoudness:
        case HostOp::SensingLoud:
        case HostOp::SensingTimer:
        case HostOp::SensingCurrent:
        case HostOp::SensingDaysSince2000:
        case HostOp::SensingUsername:
            return EffectMask::READS_HOST;
        case HostOp::SensingOf:
            return EffectMask(static_cast<uint16_t>(EffectMask::READS_HOST.bits |
                                                   EffectMask::READS_VAR.bits));
        case HostOp::EventBroadcast:
        case HostOp::ControlCreateCloneOf:
            return EffectMask::SPAWNS_OR_STOPS;
        case HostOp::EventBroadcastAndWait:
        case HostOp::LooksSwitchBackdropToAndWait:
            return EffectMask(static_cast<uint16_t>(EffectMask::SPAWNS_OR_STOPS.bits |
                                                   EffectMask::MAY_YIELD.bits |
                                                   EffectMask::WRITES_HOST.bits));
        case HostOp::MotionGlideTo:
        case HostOp::MotionGlideSecsToXY:
        case HostOp::LooksSayForSecs:
        case HostOp::LooksThinkForSecs:
        case HostOp::SoundPlayUntilDone:
        case HostOp::SensingAskAndWait:
            return EffectMask(static_cast<uint16_t>(EffectMask::WRITES_HOST.bits |
                                                   EffectMask::MAY_YIELD.bits));
        default:
            return EffectMask::WRITES_HOST;
    }
}

const std::vector<HostOp>& allHostOps() {
    static const std::vector<HostOp> ops = [] {
        std::vector<HostOp> v;
        v.reserve(kNames.size());
        for (size_t i = 0; i < kNames.size(); ++i) v.push_back(static_cast<HostOp>(i));
        return v;
    }();
    return ops;
}

} // namespace xyo::mir
