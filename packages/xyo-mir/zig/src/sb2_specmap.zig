//! xyo-mir: SB2 (Scratch 2.0) opcode spec table.
//! Port of `packages/xyo-mir/include/xyo_mir/sb2_specmap.hpp`
//! (the sb2_specmap.js-derived table). Function-style entries
//! (`whenSensorGreaterThan`) are not in this table; they are handled
//! specially by `normalizeOpSpec` in sb2_parser.zig.
//!
//! WeDo keys contain a raw U+001F separator byte (`\x1f`), matching
//! the C++ table byte for byte.

const std = @import("std");

/// One argument of an SB2 block. `typ` is `"input"`, `"field"`, or
/// null (for the dummy head element of a generated spec).
pub const ArgSpec = struct {
    typ: ?[]const u8 = null,
    input_op: ?[]const u8 = null,
    input_name: ?[]const u8 = null,
    field_name: ?[]const u8 = null,
    variable_type: ?[]const u8 = null,
};

/// Normalized SB3 opcode plus its argument map.
pub const BlockSpec = struct {
    opcode: ?[]const u8 = null,
    arg_map: []const ArgSpec = &.{},
};

/// C++-name aliases.
pub const Sb2ArgSpec = ArgSpec;
pub const Sb2BlockSpec = BlockSpec;

/// Old SB2 opcode -> normalized spec. Built at comptime; lookups are
/// allocation-free and the returned `arg_map` slices point to static
/// data.
pub const spec_map: std.StaticStringMap(BlockSpec) = .initComptime(.{
    .{ "forward:", BlockSpec{ .opcode = "motion_movesteps", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "STEPS", .field_name = null, .variable_type = null }} } },
    .{ "turnRight:", BlockSpec{ .opcode = "motion_turnright", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DEGREES", .field_name = null, .variable_type = null }} } },
    .{ "turnLeft:", BlockSpec{ .opcode = "motion_turnleft", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DEGREES", .field_name = null, .variable_type = null }} } },
    .{ "heading:", BlockSpec{ .opcode = "motion_pointindirection", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_angle", .input_name = "DIRECTION", .field_name = null, .variable_type = null }} } },
    .{ "pointTowards:", BlockSpec{ .opcode = "motion_pointtowards", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "motion_pointtowards_menu", .input_name = "TOWARDS", .field_name = null, .variable_type = null }} } },
    .{ "gotoX:y:", BlockSpec{ .opcode = "motion_gotoxy", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "X", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "Y", .field_name = null, .variable_type = null } } } },
    .{ "gotoSpriteOrMouse:", BlockSpec{ .opcode = "motion_goto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "motion_goto_menu", .input_name = "TO", .field_name = null, .variable_type = null }} } },
    .{ "glideSecs:toX:y:elapsed:from:", BlockSpec{ .opcode = "motion_glidesecstoxy", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SECS", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "X", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "Y", .field_name = null, .variable_type = null } } } },
    .{ "changeXposBy:", BlockSpec{ .opcode = "motion_changexby", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DX", .field_name = null, .variable_type = null }} } },
    .{ "xpos:", BlockSpec{ .opcode = "motion_setx", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "X", .field_name = null, .variable_type = null }} } },
    .{ "changeYposBy:", BlockSpec{ .opcode = "motion_changeyby", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DY", .field_name = null, .variable_type = null }} } },
    .{ "ypos:", BlockSpec{ .opcode = "motion_sety", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "Y", .field_name = null, .variable_type = null }} } },
    .{ "bounceOffEdge", BlockSpec{ .opcode = "motion_ifonedgebounce", .arg_map = &.{} } },
    .{ "setRotationStyle", BlockSpec{ .opcode = "motion_setrotationstyle", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "STYLE", .variable_type = null }} } },
    .{ "xpos", BlockSpec{ .opcode = "motion_xposition", .arg_map = &.{} } },
    .{ "ypos", BlockSpec{ .opcode = "motion_yposition", .arg_map = &.{} } },
    .{ "heading", BlockSpec{ .opcode = "motion_direction", .arg_map = &.{} } },
    .{ "scrollRight", BlockSpec{ .opcode = "motion_scroll_right", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DISTANCE", .field_name = null, .variable_type = null }} } },
    .{ "scrollUp", BlockSpec{ .opcode = "motion_scroll_up", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DISTANCE", .field_name = null, .variable_type = null }} } },
    .{ "scrollAlign", BlockSpec{ .opcode = "motion_align_scene", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "ALIGNMENT", .variable_type = null }} } },
    .{ "xScroll", BlockSpec{ .opcode = "motion_xscroll", .arg_map = &.{} } },
    .{ "yScroll", BlockSpec{ .opcode = "motion_yscroll", .arg_map = &.{} } },
    .{ "say:duration:elapsed:from:", BlockSpec{ .opcode = "looks_sayforsecs", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "MESSAGE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SECS", .field_name = null, .variable_type = null } } } },
    .{ "say:", BlockSpec{ .opcode = "looks_say", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "text", .input_name = "MESSAGE", .field_name = null, .variable_type = null }} } },
    .{ "think:duration:elapsed:from:", BlockSpec{ .opcode = "looks_thinkforsecs", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "MESSAGE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SECS", .field_name = null, .variable_type = null } } } },
    .{ "think:", BlockSpec{ .opcode = "looks_think", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "text", .input_name = "MESSAGE", .field_name = null, .variable_type = null }} } },
    .{ "show", BlockSpec{ .opcode = "looks_show", .arg_map = &.{} } },
    .{ "hide", BlockSpec{ .opcode = "looks_hide", .arg_map = &.{} } },
    .{ "hideAll", BlockSpec{ .opcode = "looks_hideallsprites", .arg_map = &.{} } },
    .{ "lookLike:", BlockSpec{ .opcode = "looks_switchcostumeto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "looks_costume", .input_name = "COSTUME", .field_name = null, .variable_type = null }} } },
    .{ "nextCostume", BlockSpec{ .opcode = "looks_nextcostume", .arg_map = &.{} } },
    .{ "startScene", BlockSpec{ .opcode = "looks_switchbackdropto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "looks_backdrops", .input_name = "BACKDROP", .field_name = null, .variable_type = null }} } },
    .{ "changeGraphicEffect:by:", BlockSpec{ .opcode = "looks_changeeffectby", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "EFFECT", .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "CHANGE", .field_name = null, .variable_type = null } } } },
    .{ "setGraphicEffect:to:", BlockSpec{ .opcode = "looks_seteffectto", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "EFFECT", .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "VALUE", .field_name = null, .variable_type = null } } } },
    .{ "filterReset", BlockSpec{ .opcode = "looks_cleargraphiceffects", .arg_map = &.{} } },
    .{ "changeSizeBy:", BlockSpec{ .opcode = "looks_changesizeby", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "CHANGE", .field_name = null, .variable_type = null }} } },
    .{ "setSizeTo:", BlockSpec{ .opcode = "looks_setsizeto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SIZE", .field_name = null, .variable_type = null }} } },
    .{ "changeStretchBy:", BlockSpec{ .opcode = "looks_changestretchby", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "CHANGE", .field_name = null, .variable_type = null }} } },
    .{ "setStretchTo:", BlockSpec{ .opcode = "looks_setstretchto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "STRETCH", .field_name = null, .variable_type = null }} } },
    .{ "comeToFront", BlockSpec{ .opcode = "looks_gotofrontback", .arg_map = &.{} } },
    .{ "goBackByLayers:", BlockSpec{ .opcode = "looks_goforwardbackwardlayers", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_integer", .input_name = "NUM", .field_name = null, .variable_type = null }} } },
    .{ "costumeIndex", BlockSpec{ .opcode = "looks_costumenumbername", .arg_map = &.{} } },
    .{ "costumeName", BlockSpec{ .opcode = "looks_costumenumbername", .arg_map = &.{} } },
    .{ "sceneName", BlockSpec{ .opcode = "looks_backdropnumbername", .arg_map = &.{} } },
    .{ "scale", BlockSpec{ .opcode = "looks_size", .arg_map = &.{} } },
    .{ "startSceneAndWait", BlockSpec{ .opcode = "looks_switchbackdroptoandwait", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "looks_backdrops", .input_name = "BACKDROP", .field_name = null, .variable_type = null }} } },
    .{ "nextScene", BlockSpec{ .opcode = "looks_nextbackdrop", .arg_map = &.{} } },
    .{ "backgroundIndex", BlockSpec{ .opcode = "looks_backdropnumbername", .arg_map = &.{} } },
    .{ "playSound:", BlockSpec{ .opcode = "sound_play", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "sound_sounds_menu", .input_name = "SOUND_MENU", .field_name = null, .variable_type = null }} } },
    .{ "doPlaySoundAndWait", BlockSpec{ .opcode = "sound_playuntildone", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "sound_sounds_menu", .input_name = "SOUND_MENU", .field_name = null, .variable_type = null }} } },
    .{ "stopAllSounds", BlockSpec{ .opcode = "sound_stopallsounds", .arg_map = &.{} } },
    .{ "playDrum", BlockSpec{ .opcode = "music_playDrumForBeats", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "music_menu_DRUM", .input_name = "DRUM", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "BEATS", .field_name = null, .variable_type = null } } } },
    .{ "drum:duration:elapsed:from:", BlockSpec{ .opcode = "music_midiPlayDrumForBeats", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DRUM", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "BEATS", .field_name = null, .variable_type = null } } } },
    .{ "rest:elapsed:from:", BlockSpec{ .opcode = "music_restForBeats", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "BEATS", .field_name = null, .variable_type = null }} } },
    .{ "noteOn:duration:elapsed:from:", BlockSpec{ .opcode = "music_playNoteForBeats", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "note", .input_name = "NOTE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "BEATS", .field_name = null, .variable_type = null } } } },
    .{ "instrument:", BlockSpec{ .opcode = "music_setInstrument", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "music_menu_INSTRUMENT", .input_name = "INSTRUMENT", .field_name = null, .variable_type = null }} } },
    .{ "midiInstrument:", BlockSpec{ .opcode = "music_midiSetInstrument", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "INSTRUMENT", .field_name = null, .variable_type = null }} } },
    .{ "changeVolumeBy:", BlockSpec{ .opcode = "sound_changevolumeby", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "VOLUME", .field_name = null, .variable_type = null }} } },
    .{ "setVolumeTo:", BlockSpec{ .opcode = "sound_setvolumeto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "VOLUME", .field_name = null, .variable_type = null }} } },
    .{ "volume", BlockSpec{ .opcode = "sound_volume", .arg_map = &.{} } },
    .{ "changeTempoBy:", BlockSpec{ .opcode = "music_changeTempo", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "TEMPO", .field_name = null, .variable_type = null }} } },
    .{ "setTempoTo:", BlockSpec{ .opcode = "music_setTempo", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "TEMPO", .field_name = null, .variable_type = null }} } },
    .{ "tempo", BlockSpec{ .opcode = "music_getTempo", .arg_map = &.{} } },
    .{ "clearPenTrails", BlockSpec{ .opcode = "pen_clear", .arg_map = &.{} } },
    .{ "stampCostume", BlockSpec{ .opcode = "pen_stamp", .arg_map = &.{} } },
    .{ "putPenDown", BlockSpec{ .opcode = "pen_penDown", .arg_map = &.{} } },
    .{ "putPenUp", BlockSpec{ .opcode = "pen_penUp", .arg_map = &.{} } },
    .{ "penColor:", BlockSpec{ .opcode = "pen_setPenColorToColor", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "colour_picker", .input_name = "COLOR", .field_name = null, .variable_type = null }} } },
    .{ "changePenHueBy:", BlockSpec{ .opcode = "pen_changePenHueBy", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "HUE", .field_name = null, .variable_type = null }} } },
    .{ "setPenHueTo:", BlockSpec{ .opcode = "pen_setPenHueToNumber", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "HUE", .field_name = null, .variable_type = null }} } },
    .{ "changePenShadeBy:", BlockSpec{ .opcode = "pen_changePenShadeBy", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SHADE", .field_name = null, .variable_type = null }} } },
    .{ "setPenShadeTo:", BlockSpec{ .opcode = "pen_setPenShadeToNumber", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SHADE", .field_name = null, .variable_type = null }} } },
    .{ "changePenSizeBy:", BlockSpec{ .opcode = "pen_changePenSizeBy", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SIZE", .field_name = null, .variable_type = null }} } },
    .{ "penSize:", BlockSpec{ .opcode = "pen_setPenSizeTo", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "SIZE", .field_name = null, .variable_type = null }} } },
    .{ "senseVideoMotion", BlockSpec{ .opcode = "videoSensing_videoOn", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "videoSensing_menu_ATTRIBUTE", .input_name = "ATTRIBUTE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "videoSensing_menu_SUBJECT", .input_name = "SUBJECT", .field_name = null, .variable_type = null } } } },
    .{ "whenGreenFlag", BlockSpec{ .opcode = "event_whenflagclicked", .arg_map = &.{} } },
    .{ "whenKeyPressed", BlockSpec{ .opcode = "event_whenkeypressed", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "KEY_OPTION", .variable_type = null }} } },
    .{ "whenClicked", BlockSpec{ .opcode = "event_whenthisspriteclicked", .arg_map = &.{} } },
    .{ "whenSceneStarts", BlockSpec{ .opcode = "event_whenbackdropswitchesto", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "BACKDROP", .variable_type = null }} } },
    .{ "whenIReceive", BlockSpec{ .opcode = "event_whenbroadcastreceived", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "BROADCAST_OPTION", .variable_type = "broadcast_msg" }} } },
    .{ "broadcast:", BlockSpec{ .opcode = "event_broadcast", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "event_broadcast_menu", .input_name = "BROADCAST_INPUT", .field_name = null, .variable_type = "broadcast_msg" }} } },
    .{ "doBroadcastAndWait", BlockSpec{ .opcode = "event_broadcastandwait", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "event_broadcast_menu", .input_name = "BROADCAST_INPUT", .field_name = null, .variable_type = "broadcast_msg" }} } },
    .{ "wait:elapsed:from:", BlockSpec{ .opcode = "control_wait", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_positive_number", .input_name = "DURATION", .field_name = null, .variable_type = null }} } },
    .{ "doRepeat", BlockSpec{ .opcode = "control_repeat", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_whole_number", .input_name = "TIMES", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null } } } },
    .{ "doForever", BlockSpec{ .opcode = "control_forever", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null }} } },
    .{ "doIf", BlockSpec{ .opcode = "control_if", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "CONDITION", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null } } } },
    .{ "doIfElse", BlockSpec{ .opcode = "control_if_else", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "CONDITION", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK2", .field_name = null, .variable_type = null } } } },
    .{ "doWaitUntil", BlockSpec{ .opcode = "control_wait_until", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "CONDITION", .field_name = null, .variable_type = null }} } },
    .{ "doUntil", BlockSpec{ .opcode = "control_repeat_until", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "CONDITION", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null } } } },
    .{ "doWhile", BlockSpec{ .opcode = "control_while", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "CONDITION", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null } } } },
    .{ "doForLoop", BlockSpec{ .opcode = "control_for_each", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "VALUE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null } } } },
    .{ "stopScripts", BlockSpec{ .opcode = "control_stop", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "STOP_OPTION", .variable_type = null }} } },
    .{ "whenCloned", BlockSpec{ .opcode = "control_start_as_clone", .arg_map = &.{} } },
    .{ "createCloneOf", BlockSpec{ .opcode = "control_create_clone_of", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "control_create_clone_of_menu", .input_name = "CLONE_OPTION", .field_name = null, .variable_type = null }} } },
    .{ "deleteClone", BlockSpec{ .opcode = "control_delete_this_clone", .arg_map = &.{} } },
    .{ "COUNT", BlockSpec{ .opcode = "control_get_counter", .arg_map = &.{} } },
    .{ "INCR_COUNT", BlockSpec{ .opcode = "control_incr_counter", .arg_map = &.{} } },
    .{ "CLR_COUNT", BlockSpec{ .opcode = "control_clear_counter", .arg_map = &.{} } },
    .{ "warpSpeed", BlockSpec{ .opcode = "control_all_at_once", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "substack", .input_name = "SUBSTACK", .field_name = null, .variable_type = null }} } },
    .{ "touching:", BlockSpec{ .opcode = "sensing_touchingobject", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "sensing_touchingobjectmenu", .input_name = "TOUCHINGOBJECTMENU", .field_name = null, .variable_type = null }} } },
    .{ "touchingColor:", BlockSpec{ .opcode = "sensing_touchingcolor", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "colour_picker", .input_name = "COLOR", .field_name = null, .variable_type = null }} } },
    .{ "color:sees:", BlockSpec{ .opcode = "sensing_coloristouchingcolor", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "colour_picker", .input_name = "COLOR", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "colour_picker", .input_name = "COLOR2", .field_name = null, .variable_type = null } } } },
    .{ "distanceTo:", BlockSpec{ .opcode = "sensing_distanceto", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "sensing_distancetomenu", .input_name = "DISTANCETOMENU", .field_name = null, .variable_type = null }} } },
    .{ "doAsk", BlockSpec{ .opcode = "sensing_askandwait", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "text", .input_name = "QUESTION", .field_name = null, .variable_type = null }} } },
    .{ "answer", BlockSpec{ .opcode = "sensing_answer", .arg_map = &.{} } },
    .{ "keyPressed:", BlockSpec{ .opcode = "sensing_keypressed", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "sensing_keyoptions", .input_name = "KEY_OPTION", .field_name = null, .variable_type = null }} } },
    .{ "mousePressed", BlockSpec{ .opcode = "sensing_mousedown", .arg_map = &.{} } },
    .{ "mouseX", BlockSpec{ .opcode = "sensing_mousex", .arg_map = &.{} } },
    .{ "mouseY", BlockSpec{ .opcode = "sensing_mousey", .arg_map = &.{} } },
    .{ "soundLevel", BlockSpec{ .opcode = "sensing_loudness", .arg_map = &.{} } },
    .{ "isLoud", BlockSpec{ .opcode = "sensing_loud", .arg_map = &.{} } },
    .{ "setVideoState", BlockSpec{ .opcode = "videoSensing_videoToggle", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "videoSensing_menu_VIDEO_STATE", .input_name = "VIDEO_STATE", .field_name = null, .variable_type = null }} } },
    .{ "setVideoTransparency", BlockSpec{ .opcode = "videoSensing_setVideoTransparency", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "TRANSPARENCY", .field_name = null, .variable_type = null }} } },
    .{ "timer", BlockSpec{ .opcode = "sensing_timer", .arg_map = &.{} } },
    .{ "timerReset", BlockSpec{ .opcode = "sensing_resettimer", .arg_map = &.{} } },
    .{ "getAttribute:of:", BlockSpec{ .opcode = "sensing_of", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "PROPERTY", .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "sensing_of_object_menu", .input_name = "OBJECT", .field_name = null, .variable_type = null } } } },
    .{ "timeAndDate", BlockSpec{ .opcode = "sensing_current", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "CURRENTMENU", .variable_type = null }} } },
    .{ "timestamp", BlockSpec{ .opcode = "sensing_dayssince2000", .arg_map = &.{} } },
    .{ "getUserName", BlockSpec{ .opcode = "sensing_username", .arg_map = &.{} } },
    .{ "getUserId", BlockSpec{ .opcode = "sensing_userid", .arg_map = &.{} } },
    .{ "+", BlockSpec{ .opcode = "operator_add", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM2", .field_name = null, .variable_type = null } } } },
    .{ "-", BlockSpec{ .opcode = "operator_subtract", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM2", .field_name = null, .variable_type = null } } } },
    .{ "*", BlockSpec{ .opcode = "operator_multiply", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM2", .field_name = null, .variable_type = null } } } },
    .{ "/", BlockSpec{ .opcode = "operator_divide", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM2", .field_name = null, .variable_type = null } } } },
    .{ "randomFrom:to:", BlockSpec{ .opcode = "operator_random", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "FROM", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "TO", .field_name = null, .variable_type = null } } } },
    .{ "<", BlockSpec{ .opcode = "operator_lt", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "OPERAND1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "OPERAND2", .field_name = null, .variable_type = null } } } },
    .{ "=", BlockSpec{ .opcode = "operator_equals", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "OPERAND1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "OPERAND2", .field_name = null, .variable_type = null } } } },
    .{ ">", BlockSpec{ .opcode = "operator_gt", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "OPERAND1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "OPERAND2", .field_name = null, .variable_type = null } } } },
    .{ "&", BlockSpec{ .opcode = "operator_and", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "OPERAND1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "OPERAND2", .field_name = null, .variable_type = null } } } },
    .{ "|", BlockSpec{ .opcode = "operator_or", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "OPERAND1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "OPERAND2", .field_name = null, .variable_type = null } } } },
    .{ "not", BlockSpec{ .opcode = "operator_not", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "boolean", .input_name = "OPERAND", .field_name = null, .variable_type = null }} } },
    .{ "concatenate:with:", BlockSpec{ .opcode = "operator_join", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "STRING1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "STRING2", .field_name = null, .variable_type = null } } } },
    .{ "letter:of:", BlockSpec{ .opcode = "operator_letter_of", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_whole_number", .input_name = "LETTER", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "STRING", .field_name = null, .variable_type = null } } } },
    .{ "stringLength:", BlockSpec{ .opcode = "operator_length", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "text", .input_name = "STRING", .field_name = null, .variable_type = null }} } },
    .{ "%", BlockSpec{ .opcode = "operator_mod", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM1", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM2", .field_name = null, .variable_type = null } } } },
    .{ "rounded", BlockSpec{ .opcode = "operator_round", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM", .field_name = null, .variable_type = null }} } },
    .{ "computeFunction:of:", BlockSpec{ .opcode = "operator_mathop", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "OPERATOR", .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NUM", .field_name = null, .variable_type = null } } } },
    .{ "readVariable", BlockSpec{ .opcode = "data_variable", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = "" }} } },
    .{ "getVar:", BlockSpec{ .opcode = "data_variable", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = "" }} } },
    .{ "setVar:to:", BlockSpec{ .opcode = "data_setvariableto", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = "" }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "VALUE", .field_name = null, .variable_type = null } } } },
    .{ "changeVar:by:", BlockSpec{ .opcode = "data_changevariableby", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = "" }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "VALUE", .field_name = null, .variable_type = null } } } },
    .{ "showVariable:", BlockSpec{ .opcode = "data_showvariable", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = "" }} } },
    .{ "hideVariable:", BlockSpec{ .opcode = "data_hidevariable", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VARIABLE", .variable_type = "" }} } },
    .{ "contentsOfList:", BlockSpec{ .opcode = "data_listcontents", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" }} } },
    .{ "append:toList:", BlockSpec{ .opcode = "data_addtolist", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "ITEM", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" } } } },
    .{ "deleteLine:ofList:", BlockSpec{ .opcode = "data_deleteoflist", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_integer", .input_name = "INDEX", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" } } } },
    .{ "insert:at:ofList:", BlockSpec{ .opcode = "data_insertatlist", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "text", .input_name = "ITEM", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_integer", .input_name = "INDEX", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" } } } },
    .{ "setLine:ofList:to:", BlockSpec{ .opcode = "data_replaceitemoflist", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_integer", .input_name = "INDEX", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "ITEM", .field_name = null, .variable_type = null } } } },
    .{ "getLine:ofList:", BlockSpec{ .opcode = "data_itemoflist", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_integer", .input_name = "INDEX", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" } } } },
    .{ "lineCountOfList:", BlockSpec{ .opcode = "data_lengthoflist", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" }} } },
    .{ "list:contains:", BlockSpec{ .opcode = "data_listcontainsitem", .arg_map = &.{ ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" }, ArgSpec{ .typ = "input", .input_op = "text", .input_name = "ITEM", .field_name = null, .variable_type = null } } } },
    .{ "showList:", BlockSpec{ .opcode = "data_showlist", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" }} } },
    .{ "hideList:", BlockSpec{ .opcode = "data_hidelist", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "LIST", .variable_type = "list" }} } },
    .{ "procDef", BlockSpec{ .opcode = "procedures_definition", .arg_map = &.{} } },
    .{ "getParam", BlockSpec{ .opcode = "argument_reporter_string_number", .arg_map = &.{ArgSpec{ .typ = "field", .input_op = null, .input_name = null, .field_name = "VALUE", .variable_type = null }} } },
    .{ "call", BlockSpec{ .opcode = "procedures_call", .arg_map = &.{} } },
    .{ "LEGO WeDo 2.0\x1fmotorOnFor", BlockSpec{ .opcode = "wedo2_motorOnFor", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DURATION", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0.motorOnFor", BlockSpec{ .opcode = "wedo2_motorOnFor", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DURATION", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0\x1fmotorOn", BlockSpec{ .opcode = "wedo2_motorOn", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0.motorOn", BlockSpec{ .opcode = "wedo2_motorOn", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0\x1fmotorOff", BlockSpec{ .opcode = "wedo2_motorOff", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0.motorOff", BlockSpec{ .opcode = "wedo2_motorOff", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0\x1fstartMotorPower", BlockSpec{ .opcode = "wedo2_startMotorPower", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "POWER", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0.startMotorPower", BlockSpec{ .opcode = "wedo2_startMotorPower", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "POWER", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0\x1fsetMotorDirection", BlockSpec{ .opcode = "wedo2_setMotorDirection", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_DIRECTION", .input_name = "MOTOR_DIRECTION", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0.setMotorDirection", BlockSpec{ .opcode = "wedo2_setMotorDirection", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_ID", .input_name = "MOTOR_ID", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "wedo2_menu_MOTOR_DIRECTION", .input_name = "MOTOR_DIRECTION", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0\x1fsetLED", BlockSpec{ .opcode = "wedo2_setLightHue", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "HUE", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0.setLED", BlockSpec{ .opcode = "wedo2_setLightHue", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "HUE", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0\x1fplayNote", BlockSpec{ .opcode = "wedo2_playNoteFor", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NOTE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DURATION", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0.playNote", BlockSpec{ .opcode = "wedo2_playNoteFor", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "NOTE", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "DURATION", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0\x1fwhenDistance", BlockSpec{ .opcode = "wedo2_whenDistance", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_OP", .input_name = "OP", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "REFERENCE", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0.whenDistance", BlockSpec{ .opcode = "wedo2_whenDistance", .arg_map = &.{ ArgSpec{ .typ = "input", .input_op = "wedo2_menu_OP", .input_name = "OP", .field_name = null, .variable_type = null }, ArgSpec{ .typ = "input", .input_op = "math_number", .input_name = "REFERENCE", .field_name = null, .variable_type = null } } } },
    .{ "LEGO WeDo 2.0\x1fwhenTilted", BlockSpec{ .opcode = "wedo2_whenTilted", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_TILT_DIRECTION_ANY", .input_name = "TILT_DIRECTION_ANY", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0.whenTilted", BlockSpec{ .opcode = "wedo2_whenTilted", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_TILT_DIRECTION_ANY", .input_name = "TILT_DIRECTION_ANY", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0\x1fgetDistance", BlockSpec{ .opcode = "wedo2_getDistance", .arg_map = &.{} } },
    .{ "LEGO WeDo 2.0.getDistance", BlockSpec{ .opcode = "wedo2_getDistance", .arg_map = &.{} } },
    .{ "LEGO WeDo 2.0\x1fisTilted", BlockSpec{ .opcode = "wedo2_isTilted", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_TILT_DIRECTION_ANY", .input_name = "TILT_DIRECTION_ANY", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0.isTilted", BlockSpec{ .opcode = "wedo2_isTilted", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_TILT_DIRECTION_ANY", .input_name = "TILT_DIRECTION_ANY", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0\x1fgetTilt", BlockSpec{ .opcode = "wedo2_getTiltAngle", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_TILT_DIRECTION", .input_name = "TILT_DIRECTION", .field_name = null, .variable_type = null }} } },
    .{ "LEGO WeDo 2.0.getTilt", BlockSpec{ .opcode = "wedo2_getTiltAngle", .arg_map = &.{ArgSpec{ .typ = "input", .input_op = "wedo2_menu_TILT_DIRECTION", .input_name = "TILT_DIRECTION", .field_name = null, .variable_type = null }} } },
});

/// Look up an old SB2 opcode in the static table.
pub fn lookup(old_opcode: []const u8) ?BlockSpec {
    return spec_map.get(old_opcode);
}

/// Number of entries in the static table.
pub const entry_count: usize = spec_map.kvs.len;

test "specmap spot checks" {
    try std.testing.expectEqual(@as(usize, 180), entry_count);
    const fwd = lookup("forward:") orelse return error.MissingEntry;
    try std.testing.expectEqualStrings("motion_movesteps", fwd.opcode.?);
    try std.testing.expectEqual(@as(usize, 1), fwd.arg_map.len);
    try std.testing.expectEqualStrings("math_number", fwd.arg_map[0].input_op.?);
    try std.testing.expectEqualStrings("STEPS", fwd.arg_map[0].input_name.?);
    const plus = lookup("+") orelse return error.MissingEntry;
    try std.testing.expectEqualStrings("operator_add", plus.opcode.?);
    try std.testing.expectEqual(@as(usize, 2), plus.arg_map.len);
    // Empty arg maps stay empty.
    const bounce = lookup("bounceOffEdge") orelse return error.MissingEntry;
    try std.testing.expectEqual(@as(usize, 0), bounce.arg_map.len);
    // WeDo separator byte is a literal \x1f.
    const wedo = lookup("LEGO WeDo 2.0\x1fmotorOnFor") orelse return error.MissingEntry;
    try std.testing.expectEqualStrings("wedo2_motorOnFor", wedo.opcode.?);
    try std.testing.expect(lookup("LEGO WeDo 2.0.motorOnFor") != null);
    try std.testing.expect(lookup("no_such_opcode_xyz") == null);
}
