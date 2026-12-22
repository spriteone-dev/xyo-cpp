// xyo-mir: Scratch 3.0 標準 + Pen ホスト操作カタログ（Rust `src/ir/host_ops.rs` の移植）。
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "xyo_mir/types.hpp"

namespace xyo::mir {

enum class HostOp {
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

inline constexpr uint32_t kHostOpCount = 90;

/// ドット付き名前（"motion.move_steps" 形式）。Rust `HostOp::name()` と一致。
const char* hostOpName(HostOp op);

/// serde の snake_case 名（"motion_move_steps" 形式）。
const char* hostOpSerdeName(HostOp op);

/// 名前から変換。ドット形式と serde 形式の両方を受け付ける。
std::optional<HostOp> hostOpFromName(std::string_view name);

/// 結果型（reporter のみ。非 reporter は nullopt）。
std::optional<std::pair<ValType, TypeMask>> hostOpResultType(HostOp op);

bool hostOpMayYield(HostOp op);
EffectMask hostOpEffects(HostOp op);

/// 全 HostOp（列挙順）。
const std::vector<HostOp>& allHostOps();

// snake_case エイリアス（Rust メソッド名準拠）
inline std::optional<HostOp> host_op_from_name(std::string_view n) { return hostOpFromName(n); }
inline bool host_op_may_yield(HostOp op) { return hostOpMayYield(op); }
inline EffectMask host_op_effects(HostOp op) { return hostOpEffects(op); }
inline std::optional<std::pair<ValType, TypeMask>> host_op_result_type(HostOp op) {
    return hostOpResultType(op);
}

} // namespace xyo::mir
