// xyo-mir: Scratch 3.0 標準 + Pen ホスト操作カタログ（C++ `xyo_mir/host_ops.hpp` /
// `src/host_ops.cpp` の移植。Rust `src/ir/host_ops.rs` が元）。

const std = @import("std");
const types = @import("types.zig");

const ValType = types.ValType;
const TypeMask = types.TypeMask;
const EffectMask = types.EffectMask;

pub const HostOp = enum {
    // Motion
    MotionMoveSteps,
    MotionTurnRight,
    MotionTurnLeft,
    MotionGoto,
    MotionGotoXY,
    MotionGlideTo,
    MotionGlideSecsToXY,
    MotionPointInDirection,
    MotionPointTowards,
    MotionChangeXBy,
    MotionSetX,
    MotionChangeYBy,
    MotionSetY,
    MotionIfOnEdgeBounce,
    MotionSetRotationStyle,
    MotionXPosition,
    MotionYPosition,
    MotionDirection,

    // Looks
    LooksSay,
    LooksSayForSecs,
    LooksThink,
    LooksThinkForSecs,
    LooksSwitchCostumeTo,
    LooksNextCostume,
    LooksSwitchBackdropTo,
    LooksSwitchBackdropToAndWait,
    LooksNextBackdrop,
    LooksChangeSizeBy,
    LooksSetSizeTo,
    LooksChangeEffectBy,
    LooksSetEffectTo,
    LooksClearGraphicEffects,
    LooksShow,
    LooksHide,
    LooksGotoFrontBack,
    LooksGoForwardBackwardLayers,
    LooksCostumeNumberName,
    LooksBackdropNumberName,
    LooksSize,

    // Sound
    SoundPlay,
    SoundPlayUntilDone,
    SoundStopAllSounds,
    SoundChangeEffectBy,
    SoundSetEffectTo,
    SoundClearEffects,
    SoundChangeVolumeBy,
    SoundSetVolumeTo,
    SoundVolume,

    // Event
    EventBroadcast,
    EventBroadcastAndWait,

    // Control (host-backed)
    ControlCreateCloneOf,
    ControlGetCounter,
    ControlIncrCounter,
    ControlClearCounter,

    // Sensing
    SensingTouchingObject,
    SensingTouchingColor,
    SensingColorIsTouchingColor,
    SensingDistanceTo,
    SensingAskAndWait,
    SensingAnswer,
    SensingKeyPressed,
    SensingMouseDown,
    SensingMouseX,
    SensingMouseY,
    SensingSetDragMode,
    SensingLoudness,
    SensingLoud,
    SensingTimer,
    SensingResetTimer,
    SensingOf,
    SensingCurrent,
    SensingDaysSince2000,
    SensingUsername,

    // Data UI monitors
    DataShowVariable,
    DataHideVariable,
    DataShowList,
    DataHideList,

    // Pen extension
    PenClear,
    PenStamp,
    PenDown,
    PenUp,
    PenSetColorToColor,
    PenChangeColorParamBy,
    PenSetColorParamTo,
    PenChangeSizeBy,
    PenSetSizeTo,
    PenSetHueLegacy,
    PenChangeHueLegacy,
    PenSetShadeLegacy,
    PenChangeShadeLegacy,
};

pub const kHostOpCount: u32 = 90;

// 列挙順と必ず一致させる（kNames[i] は HostOp(i) の名前）。
const kNames = [_][]const u8{
    // Motion (18)
    "motion.move_steps",               "motion.turn_right",                 "motion.turn_left",          "motion.goto",
    "motion.goto_xy",                  "motion.glide_to",                   "motion.glide_secs_to_xy",   "motion.point_in_direction",
    "motion.point_towards",            "motion.change_x_by",                "motion.set_x",              "motion.change_y_by",
    "motion.set_y",                    "motion.if_on_edge_bounce",          "motion.set_rotation_style", "motion.x_position",
    "motion.y_position",               "motion.direction",
    // Looks (21)
                     "looks.say",                 "looks.say_for_secs",
    "looks.think",                     "looks.think_for_secs",              "looks.switch_costume_to",   "looks.next_costume",
    "looks.switch_backdrop_to",        "looks.switch_backdrop_to_and_wait", "looks.next_backdrop",       "looks.change_size_by",
    "looks.set_size_to",               "looks.change_effect_by",            "looks.set_effect_to",       "looks.clear_graphic_effects",
    "looks.show",                      "looks.hide",                        "looks.goto_front_back",     "looks.go_forward_backward_layers",
    "looks.costume_number_name",       "looks.backdrop_number_name",        "looks.size",
    // Sound (9)
                   "sound.play",
    "sound.play_until_done",           "sound.stop_all_sounds",             "sound.change_effect_by",    "sound.set_effect_to",
    "sound.clear_effects",             "sound.change_volume_by",            "sound.set_volume_to",       "sound.volume",
    // Event (2)
    "event.broadcast",                 "event.broadcast_and_wait",
    // Control (4)
             "control.create_clone_of",   "control.get_counter",
    "control.incr_counter",            "control.clear_counter",
    // Sensing (19)
                "sensing.touching_object",   "sensing.touching_color",
    "sensing.color_is_touching_color", "sensing.distance_to",               "sensing.ask_and_wait",      "sensing.answer",
    "sensing.key_pressed",             "sensing.mouse_down",                "sensing.mouse_x",           "sensing.mouse_y",
    "sensing.set_drag_mode",           "sensing.loudness",                  "sensing.loud",              "sensing.timer",
    "sensing.reset_timer",             "sensing.of",                        "sensing.current",           "sensing.days_since_2000",
    "sensing.username",
    // Data (4)
                   "data.show_variable",                "data.hide_variable",        "data.show_list",
    "data.hide_list",
    // Pen (13)
                     "pen.clear",                         "pen.stamp",                 "pen.down",
    "pen.up",                          "pen.set_color_to_color",            "pen.change_color_param_by", "pen.set_color_param_to",
    "pen.change_size_by",              "pen.set_size_to",                   "pen.set_hue_legacy",        "pen.change_hue_legacy",
    "pen.set_shade_legacy",            "pen.change_shade_legacy",
};

// serde の snake_case 名（kNames のドットを '_' に置換し、serde
// rename_all="snake_case" の実際の出力に合わせた例外 3 件を適用したもの:
// MotionGotoXY → "motion_goto_x_y"、MotionGlideSecsToXY →
// "motion_glide_secs_to_x_y"、SensingDaysSince2000 → "sensing_days_since2000"
// （XY は x_y、数字は直前の単語に付く。Rust 側で全 90 種を検証済み）。
const kSerdeNames = [_][]const u8{
    "motion_move_steps",         "motion_turn_right",                 "motion_turn_left",
    "motion_goto",               "motion_goto_x_y",                   "motion_glide_to",
    "motion_glide_secs_to_x_y",  "motion_point_in_direction",         "motion_point_towards",
    "motion_change_x_by",        "motion_set_x",                      "motion_change_y_by",
    "motion_set_y",              "motion_if_on_edge_bounce",          "motion_set_rotation_style",
    "motion_x_position",         "motion_y_position",                 "motion_direction",
    "looks_say",                 "looks_say_for_secs",                "looks_think",
    "looks_think_for_secs",      "looks_switch_costume_to",           "looks_next_costume",
    "looks_switch_backdrop_to",  "looks_switch_backdrop_to_and_wait", "looks_next_backdrop",
    "looks_change_size_by",      "looks_set_size_to",                 "looks_change_effect_by",
    "looks_set_effect_to",       "looks_clear_graphic_effects",       "looks_show",
    "looks_hide",                "looks_goto_front_back",             "looks_go_forward_backward_layers",
    "looks_costume_number_name", "looks_backdrop_number_name",        "looks_size",
    "sound_play",                "sound_play_until_done",             "sound_stop_all_sounds",
    "sound_change_effect_by",    "sound_set_effect_to",               "sound_clear_effects",
    "sound_change_volume_by",    "sound_set_volume_to",               "sound_volume",
    "event_broadcast",           "event_broadcast_and_wait",          "control_create_clone_of",
    "control_get_counter",       "control_incr_counter",              "control_clear_counter",
    "sensing_touching_object",   "sensing_touching_color",            "sensing_color_is_touching_color",
    "sensing_distance_to",       "sensing_ask_and_wait",              "sensing_answer",
    "sensing_key_pressed",       "sensing_mouse_down",                "sensing_mouse_x",
    "sensing_mouse_y",           "sensing_set_drag_mode",             "sensing_loudness",
    "sensing_loud",              "sensing_timer",                     "sensing_reset_timer",
    "sensing_of",                "sensing_current",                   "sensing_days_since2000",
    "sensing_username",          "data_show_variable",                "data_hide_variable",
    "data_show_list",            "data_hide_list",                    "pen_clear",
    "pen_stamp",                 "pen_down",                          "pen_up",
    "pen_set_color_to_color",    "pen_change_color_param_by",         "pen_set_color_param_to",
    "pen_change_size_by",        "pen_set_size_to",                   "pen_set_hue_legacy",
    "pen_change_hue_legacy",     "pen_set_shade_legacy",              "pen_change_shade_legacy",
};

var all_ops_storage = blk: {
    var ops: [kHostOpCount]HostOp = undefined;
    for (0..kHostOpCount) |i| {
        ops[i] = @enumFromInt(i);
    }
    break :blk ops;
};

/// 全 HostOp（列挙順）。
pub const all_ops: []const HostOp = all_ops_storage[0..];

/// 結果型（reporter のみ。非 reporter は null）。
pub const ResultType = struct {
    ty: ValType,
    mask: TypeMask,
};

/// ドット付き名前（"motion.move_steps" 形式）。Rust `HostOp::name()` と一致。
pub fn hostOpName(op: HostOp) []const u8 {
    const idx = @intFromEnum(op);
    if (idx >= kNames.len) return "";
    return kNames[idx];
}

/// serde の snake_case 名（"motion_move_steps" 形式）。
pub fn hostOpSerdeName(op: HostOp) []const u8 {
    const idx = @intFromEnum(op);
    if (idx >= kSerdeNames.len) return "";
    return kSerdeNames[idx];
}

/// 名前から変換。ドット形式と serde 形式の両方を受け付ける。
pub fn hostOpFromName(name: []const u8) ?HostOp {
    for (kNames, 0..) |dot_name, i| {
        const op: HostOp = @enumFromInt(i);
        if (std.mem.eql(u8, name, dot_name) or std.mem.eql(u8, name, hostOpSerdeName(op))) {
            return op;
        }
    }
    return null;
}

/// 結果型（reporter のみ。非 reporter は null）。
pub fn hostOpResultType(op: HostOp) ?ResultType {
    return switch (op) {
        .MotionXPosition,
        .MotionYPosition,
        .MotionDirection,
        .LooksSize,
        .SoundVolume,
        .ControlGetCounter,
        .SensingDistanceTo,
        .SensingMouseX,
        .SensingMouseY,
        .SensingLoudness,
        .SensingTimer,
        .SensingCurrent,
        .SensingDaysSince2000,
        => .{ .ty = .f64, .mask = TypeMask.NUMBER_REAL },
        .SensingTouchingObject,
        .SensingTouchingColor,
        .SensingColorIsTouchingColor,
        .SensingKeyPressed,
        .SensingMouseDown,
        .SensingLoud,
        => .{ .ty = .bool, .mask = TypeMask.BOOLEAN },
        .SensingAnswer,
        .SensingUsername,
        => .{ .ty = .str, .mask = TypeMask.STRING },
        .LooksCostumeNumberName,
        .LooksBackdropNumberName,
        .SensingOf,
        => .{ .ty = .any, .mask = TypeMask.ANY },
        else => null,
    };
}

pub fn hostOpMayYield(op: HostOp) bool {
    return switch (op) {
        .MotionGlideTo,
        .MotionGlideSecsToXY,
        .LooksSayForSecs,
        .LooksThinkForSecs,
        .LooksSwitchBackdropToAndWait,
        .SoundPlayUntilDone,
        .EventBroadcastAndWait,
        .SensingAskAndWait,
        => true,
        else => false,
    };
}

pub fn hostOpEffects(op: HostOp) EffectMask {
    return switch (op) {
        .MotionXPosition,
        .MotionYPosition,
        .MotionDirection,
        .LooksCostumeNumberName,
        .LooksBackdropNumberName,
        .LooksSize,
        .SoundVolume,
        .ControlGetCounter,
        .SensingTouchingObject,
        .SensingTouchingColor,
        .SensingColorIsTouchingColor,
        .SensingDistanceTo,
        .SensingAnswer,
        .SensingKeyPressed,
        .SensingMouseDown,
        .SensingMouseX,
        .SensingMouseY,
        .SensingLoudness,
        .SensingLoud,
        .SensingTimer,
        .SensingCurrent,
        .SensingDaysSince2000,
        .SensingUsername,
        => EffectMask.READS_HOST,
        .SensingOf => .{ .bits = EffectMask.READS_HOST.bits | EffectMask.READS_VAR.bits },
        .EventBroadcast,
        .ControlCreateCloneOf,
        => EffectMask.SPAWNS_OR_STOPS,
        .EventBroadcastAndWait,
        .LooksSwitchBackdropToAndWait,
        => .{ .bits = EffectMask.SPAWNS_OR_STOPS.bits | EffectMask.MAY_YIELD.bits | EffectMask.WRITES_HOST.bits },
        .MotionGlideTo,
        .MotionGlideSecsToXY,
        .LooksSayForSecs,
        .LooksThinkForSecs,
        .SoundPlayUntilDone,
        .SensingAskAndWait,
        => .{ .bits = EffectMask.WRITES_HOST.bits | EffectMask.MAY_YIELD.bits },
        else => EffectMask.WRITES_HOST,
    };
}

/// 全 HostOp（列挙順）。
pub fn allHostOps() []const HostOp {
    return all_ops;
}

// snake_case エイリアス（Rust メソッド名準拠）
pub const host_op_from_name = hostOpFromName;
pub const host_op_may_yield = hostOpMayYield;
pub const host_op_effects = hostOpEffects;
pub const host_op_result_type = hostOpResultType;
pub const host_op_name = hostOpName;
pub const host_op_serde_name = hostOpSerdeName;
pub const all_host_ops = allHostOps;

test "host op catalog" {
    try std.testing.expectEqual(@as(usize, kHostOpCount), all_ops.len);
    try std.testing.expectEqual(@as(usize, kHostOpCount), kNames.len);
    try std.testing.expectEqual(@as(usize, kHostOpCount), kSerdeNames.len);
    // Every HostOp round-trips through both name forms.
    for (all_ops) |op| {
        try std.testing.expectEqual(op, hostOpFromName(hostOpName(op)).?);
        try std.testing.expectEqual(op, hostOpFromName(hostOpSerdeName(op)).?);
    }
    try std.testing.expectEqual(@as(?HostOp, null), hostOpFromName("nope.nope"));
    // serde 例外 3 件。
    try std.testing.expectEqualStrings("motion_goto_x_y", hostOpSerdeName(.MotionGotoXY));
    try std.testing.expectEqualStrings("motion_glide_secs_to_x_y", hostOpSerdeName(.MotionGlideSecsToXY));
    try std.testing.expectEqualStrings("sensing_days_since2000", hostOpSerdeName(.SensingDaysSince2000));
    try std.testing.expectEqualStrings("motion.move_steps", hostOpName(.MotionMoveSteps));
}

test "host op result types, yield, effects" {
    const f64_t = hostOpResultType(.MotionXPosition).?;
    try std.testing.expectEqual(ValType.f64, f64_t.ty);
    try std.testing.expectEqual(TypeMask.NUMBER_REAL, f64_t.mask);
    try std.testing.expectEqual(ValType.bool, hostOpResultType(.SensingMouseDown).?.ty);
    try std.testing.expectEqual(ValType.str, hostOpResultType(.SensingAnswer).?.ty);
    try std.testing.expectEqual(ValType.any, hostOpResultType(.SensingOf).?.ty);
    try std.testing.expectEqual(@as(?ResultType, null), hostOpResultType(.MotionMoveSteps));

    try std.testing.expect(hostOpMayYield(.SensingAskAndWait));
    try std.testing.expect(hostOpMayYield(.EventBroadcastAndWait));
    try std.testing.expect(!hostOpMayYield(.MotionMoveSteps));

    try std.testing.expectEqual(EffectMask.WRITES_HOST, hostOpEffects(.MotionMoveSteps));
    try std.testing.expectEqual(EffectMask.READS_HOST, hostOpEffects(.SensingTimer));
    try std.testing.expectEqual(@as(u16, EffectMask.READS_HOST.bits | EffectMask.READS_VAR.bits), hostOpEffects(.SensingOf).bits);
    try std.testing.expectEqual(@as(u16, EffectMask.SPAWNS_OR_STOPS.bits | EffectMask.MAY_YIELD.bits | EffectMask.WRITES_HOST.bits), hostOpEffects(.EventBroadcastAndWait).bits);
    try std.testing.expectEqual(@as(u16, EffectMask.WRITES_HOST.bits | EffectMask.MAY_YIELD.bits), hostOpEffects(.MotionGlideTo).bits);
}
