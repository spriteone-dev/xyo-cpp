// xyo-mir: 構造化 SSA IR モデル（Rust `src/ir/model.rs` の移植、Schema v2）。
// Op はタグ付き平坦構造体（kind + 専用ペイロード欄）。Region は Box<Region> で保持し、
// 値意味論で深くコピーできるため opt パスでのコピー/書き換えが安全。
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xyo_mir/host_ops.hpp"
#include "xyo_mir/json.hpp"
#include "xyo_mir/types.hpp"

namespace xyo::mir {

using ValueId = uint32_t;
using VarId = uint32_t;
using ListId = uint32_t;
using ProcId = uint32_t;
using StrId = uint32_t;
using StringId = uint32_t;
using BroadcastId = uint32_t;

struct Region;
struct Op;
struct OpNode;

/// 値意味論のスマートポインタ。コピーで内包値を深くコピーする。
template <typename T>
struct Box {
    std::shared_ptr<T> ptr_;

    Box() : ptr_(std::make_shared<T>()) {}
    explicit Box(std::shared_ptr<T> p) : ptr_(std::move(p)) {}
    Box(const T& v) : ptr_(std::make_shared<T>(v)) {}
    Box(T&& v) : ptr_(std::make_shared<T>(std::move(v))) {}
    Box(const Box& o) : ptr_(o.ptr_ ? std::make_shared<T>(*o.ptr_) : std::make_shared<T>()) {}
    Box(Box&&) noexcept = default;

    Box& operator=(const Box& o) {
        if (this != &o) {
            ptr_ = o.ptr_ ? std::make_shared<T>(*o.ptr_) : std::make_shared<T>();
        }
        return *this;
    }
    Box& operator=(Box&&) noexcept = default;
    Box& operator=(const T& v) {
        if (!ptr_) ptr_ = std::make_shared<T>();
        *ptr_ = v;
        return *this;
    }
    Box& operator=(T&& v) {
        if (!ptr_) ptr_ = std::make_shared<T>();
        *ptr_ = std::move(v);
        return *this;
    }

    T& operator*() {
        if (!ptr_) ptr_ = std::make_shared<T>();
        return *ptr_;
    }
    const T& operator*() const {
        static const T kEmpty{};
        return ptr_ ? *ptr_ : kEmpty;
    }
    T* operator->() {
        if (!ptr_) ptr_ = std::make_shared<T>();
        return ptr_.get();
    }
    const T* operator->() const { return ptr_ ? ptr_.get() : nullptr; }
    T& value() { return **this; }
    const T& value() const { return **this; }
    const T& get() const { return **this; }
    explicit operator bool() const { return ptr_ != nullptr; }

    bool operator==(const Box& o) const {
        if (ptr_ && o.ptr_) return *ptr_ == *o.ptr_;
        return !ptr_ && !o.ptr_;
    }
    bool operator!=(const Box& o) const { return !(*this == o); }
};

/// Region の型付き別名・clone ヘルパ。
using BoxRegion = Box<Region>;

struct SourceRef {
    std::string target;
    std::string blockId;
    std::string opcode;

    bool operator==(const SourceRef& o) const {
        return target == o.target && blockId == o.blockId && opcode == o.opcode;
    }
    bool operator!=(const SourceRef& o) const { return !(*this == o); }
};
using SourceSpan = SourceRef;

enum class VariableScope {
    Global,
    Sprite,
    Local = Sprite,
};

inline const char* variableScopeName(VariableScope s) {
    return s == VariableScope::Global ? "global" : "sprite";
}
inline std::optional<VariableScope> variableScopeFromName(std::string_view s) {
    if (s == "global") return VariableScope::Global;
    if (s == "sprite" || s == "local") return VariableScope::Sprite;
    return std::nullopt;
}

enum class TargetKind {
    Stage,
    Sprite,
};

inline const char* targetKindName(TargetKind k) {
    return k == TargetKind::Stage ? "stage" : "sprite";
}
inline std::optional<TargetKind> targetKindFromName(std::string_view s) {
    if (s == "stage") return TargetKind::Stage;
    if (s == "sprite") return TargetKind::Sprite;
    return std::nullopt;
}

enum class StopKind {
    ThisScript,
    OtherScriptsInSprite,
    All,
    DeleteClone,
};

inline const char* stopKindName(StopKind k) {
    switch (k) {
        case StopKind::ThisScript: return "this_script";
        case StopKind::OtherScriptsInSprite: return "other_scripts_in_sprite";
        case StopKind::All: return "all";
        case StopKind::DeleteClone: return "delete_clone";
    }
    return "this_script";
}
inline std::optional<StopKind> stopKindFromName(std::string_view s) {
    if (s == "this_script") return StopKind::ThisScript;
    if (s == "other_scripts_in_sprite") return StopKind::OtherScriptsInSprite;
    if (s == "all") return StopKind::All;
    if (s == "delete_clone") return StopKind::DeleteClone;
    return std::nullopt;
}

enum class ListBinOp {
    Add,
    Sub,
    Mul,
    Div,
};

inline const char* listBinOpName(ListBinOp op) {
    switch (op) {
        case ListBinOp::Add: return "add";
        case ListBinOp::Sub: return "sub";
        case ListBinOp::Mul: return "mul";
        case ListBinOp::Div: return "div";
    }
    return "add";
}
inline std::optional<ListBinOp> listBinOpFromName(std::string_view s) {
    if (s == "add") return ListBinOp::Add;
    if (s == "sub") return ListBinOp::Sub;
    if (s == "mul") return ListBinOp::Mul;
    if (s == "div") return ListBinOp::Div;
    return std::nullopt;
}

enum class PollOp {
    WaitSecs,
    Glide,
    BroadcastAndWait,
    AskAndWait,
    PlaySoundUntilDone,
};

inline const char* pollOpName(PollOp op) {
    switch (op) {
        case PollOp::WaitSecs: return "wait_secs";
        case PollOp::Glide: return "glide";
        case PollOp::BroadcastAndWait: return "broadcast_and_wait";
        case PollOp::AskAndWait: return "ask_and_wait";
        case PollOp::PlaySoundUntilDone: return "play_sound_until_done";
    }
    return "wait_secs";
}
inline std::optional<PollOp> pollOpFromName(std::string_view s) {
    if (s == "wait_secs") return PollOp::WaitSecs;
    if (s == "glide") return PollOp::Glide;
    if (s == "broadcast_and_wait") return PollOp::BroadcastAndWait;
    if (s == "ask_and_wait") return PollOp::AskAndWait;
    if (s == "play_sound_until_done") return PollOp::PlaySoundUntilDone;
    return std::nullopt;
}

/// Hat 種別（tagged）。serde では {"kind": ..., "value": ...} 形式。
struct HatKind {
    enum class Kind {
        GreenFlag,
        KeyPressed,
        SpriteClicked,
        StageClicked,
        BackdropSwitch,
        Broadcast,
        WhenGreaterThan,
        CloneStart,
        Unknown,
    };

    Kind kind = Kind::GreenFlag;
    std::string value;

    HatKind() = default;
    HatKind(Kind k, std::string v = {}) : kind(k), value(std::move(v)) {}

    static HatKind greenFlag() { return HatKind(Kind::GreenFlag); }
    static HatKind GreenFlag() { return greenFlag(); }
    static HatKind keyPressed(std::string v) { return HatKind(Kind::KeyPressed, std::move(v)); }
    static HatKind KeyPressed(std::string v) { return keyPressed(std::move(v)); }
    static HatKind spriteClicked() { return HatKind(Kind::SpriteClicked); }
    static HatKind SpriteClicked() { return spriteClicked(); }
    static HatKind stageClicked() { return HatKind(Kind::StageClicked); }
    static HatKind StageClicked() { return stageClicked(); }
    static HatKind backdropSwitch(std::string v) { return HatKind(Kind::BackdropSwitch, std::move(v)); }
    static HatKind BackdropSwitch(std::string v) { return backdropSwitch(std::move(v)); }
    static HatKind broadcast(std::string v) { return HatKind(Kind::Broadcast, std::move(v)); }
    static HatKind Broadcast(std::string v) { return broadcast(std::move(v)); }
    static HatKind whenGreaterThan(std::string v) { return HatKind(Kind::WhenGreaterThan, std::move(v)); }
    static HatKind WhenGreaterThan(std::string v) { return whenGreaterThan(std::move(v)); }
    static HatKind cloneStart() { return HatKind(Kind::CloneStart); }
    static HatKind CloneStart() { return cloneStart(); }
    static HatKind unknown(std::string v) { return HatKind(Kind::Unknown, std::move(v)); }
    static HatKind Unknown(std::string v) { return unknown(std::move(v)); }

    bool hasValue() const {
        return kind == Kind::KeyPressed || kind == Kind::BackdropSwitch ||
               kind == Kind::Broadcast || kind == Kind::WhenGreaterThan ||
               kind == Kind::Unknown;
    }
    const char* kindName() const;
    bool operator==(const HatKind& o) const { return kind == o.kind && value == o.value; }
    bool operator!=(const HatKind& o) const { return !(*this == o); }
};

/// スケジューラ yield 種別。serde では単独文字列、WaitPoll のみ {"wait_poll": ...}。
struct YieldKind {
    enum class Kind {
        Loop,
        WarpCheck,
        Tick,
        RecursiveCall,
        WaitPoll,
    };

    Kind kind = Kind::Loop;
    PollOp poll = PollOp::WaitSecs;

    YieldKind() = default;
    YieldKind(Kind k, PollOp p = PollOp::WaitSecs) : kind(k), poll(p) {}

    static YieldKind loop() { return YieldKind(Kind::Loop); }
    static YieldKind Loop() { return loop(); }
    static YieldKind warpCheck() { return YieldKind(Kind::WarpCheck); }
    static YieldKind WarpCheck() { return warpCheck(); }
    static YieldKind tick() { return YieldKind(Kind::Tick); }
    static YieldKind Tick() { return tick(); }
    static YieldKind recursiveCall() { return YieldKind(Kind::RecursiveCall); }
    static YieldKind RecursiveCall() { return recursiveCall(); }
    static YieldKind waitPoll(PollOp p) { return YieldKind(Kind::WaitPoll, p); }
    static YieldKind WaitPoll(PollOp p) { return waitPoll(p); }

    const char* kindName() const;
    bool operator==(const YieldKind& o) const { return kind == o.kind && poll == o.poll; }
    bool operator!=(const YieldKind& o) const { return !(*this == o); }
};

inline const char* hatKindName(HatKind::Kind k) {
    switch (k) {
        case HatKind::Kind::GreenFlag: return "green_flag";
        case HatKind::Kind::KeyPressed: return "key_pressed";
        case HatKind::Kind::SpriteClicked: return "sprite_clicked";
        case HatKind::Kind::StageClicked: return "stage_clicked";
        case HatKind::Kind::BackdropSwitch: return "backdrop_switch";
        case HatKind::Kind::Broadcast: return "broadcast";
        case HatKind::Kind::WhenGreaterThan: return "when_greater_than";
        case HatKind::Kind::CloneStart: return "clone_start";
        case HatKind::Kind::Unknown: return "unknown";
    }
    return "unknown";
}
inline std::optional<HatKind::Kind> hatKindFromName(std::string_view s) {
    if (s == "green_flag") return HatKind::Kind::GreenFlag;
    if (s == "key_pressed") return HatKind::Kind::KeyPressed;
    if (s == "sprite_clicked") return HatKind::Kind::SpriteClicked;
    if (s == "stage_clicked") return HatKind::Kind::StageClicked;
    if (s == "backdrop_switch") return HatKind::Kind::BackdropSwitch;
    if (s == "broadcast") return HatKind::Kind::Broadcast;
    if (s == "when_greater_than") return HatKind::Kind::WhenGreaterThan;
    if (s == "clone_start") return HatKind::Kind::CloneStart;
    if (s == "unknown") return HatKind::Kind::Unknown;
    return std::nullopt;
}
inline const char* HatKind::kindName() const { return hatKindName(kind); }

inline const char* yieldKindName(YieldKind::Kind k) {
    switch (k) {
        case YieldKind::Kind::Loop: return "loop";
        case YieldKind::Kind::WarpCheck: return "warp_check";
        case YieldKind::Kind::Tick: return "tick";
        case YieldKind::Kind::RecursiveCall: return "recursive_call";
        case YieldKind::Kind::WaitPoll: return "wait_poll";
    }
    return "loop";
}
inline const char* YieldKind::kindName() const { return yieldKindName(kind); }

/// Op バリアント種別（全 89）。
enum class OpKind {
    ConstF64,
    ConstI64,
    ConstBool,
    ConstStr,
    CastToNum,
    CastToNumOrNan,
    CastToBool,
    CastToStr,
    CastBox,
    ScAdd,
    ScSub,
    ScMul,
    ScDiv,
    ScMod,
    ScEq,
    ScLt,
    ScGt,
    ScJoin,
    ScLetterOf,
    ScStrLen,
    ScStrContains,
    ScRandom,
    F64Add,
    F64Sub,
    F64Mul,
    F64Div,
    F64Mod,
    F64Neg,
    F64Abs,
    F64Floor,
    F64Ceil,
    F64Round,
    F64Sqrt,
    F64Sin,
    F64Cos,
    F64Tan,
    F64Asin,
    F64Acos,
    F64Atan,
    F64Ln,
    F64Log10,
    F64Exp,
    F64Pow10,
    F64Eq,
    F64Lt,
    F64Gt,
    I64Add,
    I64Sub,
    I64Mul,
    I64Eq,
    I64Lt,
    I64Gt,
    I64ToF64,
    F64ToI64,
    BoolNot,
    BoolAnd,
    BoolOr,
    VarGet,
    VarSet,
    VarGetF64,
    VarSetF64,
    ListGet,
    ListGetF64,
    ListReplace,
    ListReplaceF64,
    ListPush,
    ListInsert,
    ListDelete,
    ListDeleteAll,
    ListLen,
    ListIndexOf,
    ListContains,
    ListContents,
    ListZip,
    ListMapScalar,
    CtrlIf,
    CtrlRepeat,
    CtrlForEach,
    CtrlWhile,
    CtrlForever,
    CtrlYieldValues,
    CtrlContinue,
    CtrlCall,
    CtrlReturn,
    CtrlStop,
    Yield,
    Host,
    ExtCall,
    HostCall,
};

inline constexpr uint32_t kOpKindCount = 89;

/// serde の snake_case 名（"const_f64" 形式）。
const char* opKindSerdeName(OpKind kind);
std::optional<OpKind> opKindFromSerdeName(std::string_view name);

struct Op {
    using Kind = OpKind;

    OpKind kind = OpKind::ConstF64;

    // 定数ペイロード
    double f64Value = 0.0;
    int64_t i64Value = 0;
    bool boolValue = false;
    StrId strValue = 0;

    // 汎用被演算子（単項は a、2 項は a,b）
    ValueId a = 0;
    ValueId b = 0;

    // 変数・リスト系の名前付き欄
    VarId var = 0;
    ValueId value = 0;
    ListId list = 0;
    ValueId index = 0;
    ValueId item = 0;

    // ListZip / ListMapScalar
    ListId dst = 0;
    ListId lhs = 0;
    ListId rhs = 0;
    ListId src = 0;
    ListBinOp listBinOp = ListBinOp::Add;
    ValueId len = 0;
    ValueId scalar = 0;

    // 制御系
    ValueId cond = 0;
    ValueId count = 0;
    std::vector<ValueId> initArgs;
    Box<Region> body;
    Box<Region> thenRegion;
    std::optional<Box<Region>> elseRegion;
    Box<Region> condRegion;
    Box<Region> bodyRegion;
    std::vector<ValueId> values; // CtrlYieldValues / CtrlContinue
    ProcId procId = 0;
    std::vector<ValueId> args; // CtrlCall / Host / ExtCall / HostCall
    std::optional<ValueId> returnValue;
    StopKind stopKind = StopKind::ThisScript;
    YieldKind yieldKind;

    // Host / ExtCall / HostCall
    HostOp hostOp = HostOp::MotionMoveSteps;
    StrId opcode = 0;  // ExtCall.opcode
    StrId nameId = 0;  // HostCall.name
    std::vector<std::pair<StrId, StrId>> fields; // ExtCall.fields

    Op() = default;
    explicit Op(OpKind k) : kind(k) {}

    // --- ファクトリ ---
    static Op unary(OpKind k, ValueId x) { Op o(k); o.a = x; return o; }
    static Op binary(OpKind k, ValueId x, ValueId y) { Op o(k); o.a = x; o.b = y; return o; }

    static Op constF64(double v) { Op o(OpKind::ConstF64); o.f64Value = v; return o; }
    static Op constI64(int64_t v) { Op o(OpKind::ConstI64); o.i64Value = v; return o; }
    static Op constBool(bool v) { Op o(OpKind::ConstBool); o.boolValue = v; return o; }
    static Op constStr(StrId v) { Op o(OpKind::ConstStr); o.strValue = v; return o; }

    static Op castToNum(ValueId x) { return unary(OpKind::CastToNum, x); }
    static Op castToNumOrNan(ValueId x) { return unary(OpKind::CastToNumOrNan, x); }
    static Op castToBool(ValueId x) { return unary(OpKind::CastToBool, x); }
    static Op castToStr(ValueId x) { return unary(OpKind::CastToStr, x); }
    static Op castBox(ValueId x) { return unary(OpKind::CastBox, x); }

    static Op scAdd(ValueId x, ValueId y) { return binary(OpKind::ScAdd, x, y); }
    static Op scSub(ValueId x, ValueId y) { return binary(OpKind::ScSub, x, y); }
    static Op scMul(ValueId x, ValueId y) { return binary(OpKind::ScMul, x, y); }
    static Op scDiv(ValueId x, ValueId y) { return binary(OpKind::ScDiv, x, y); }
    static Op scMod(ValueId x, ValueId y) { return binary(OpKind::ScMod, x, y); }
    static Op scEq(ValueId x, ValueId y) { return binary(OpKind::ScEq, x, y); }
    static Op scLt(ValueId x, ValueId y) { return binary(OpKind::ScLt, x, y); }
    static Op scGt(ValueId x, ValueId y) { return binary(OpKind::ScGt, x, y); }
    static Op scJoin(ValueId x, ValueId y) { return binary(OpKind::ScJoin, x, y); }
    static Op scLetterOf(ValueId x, ValueId y) { return binary(OpKind::ScLetterOf, x, y); }
    static Op scStrLen(ValueId x) { return unary(OpKind::ScStrLen, x); }
    static Op scStrContains(ValueId x, ValueId y) { return binary(OpKind::ScStrContains, x, y); }
    static Op scRandom(ValueId x, ValueId y) { return binary(OpKind::ScRandom, x, y); }

    static Op f64Add(ValueId x, ValueId y) { return binary(OpKind::F64Add, x, y); }
    static Op f64Sub(ValueId x, ValueId y) { return binary(OpKind::F64Sub, x, y); }
    static Op f64Mul(ValueId x, ValueId y) { return binary(OpKind::F64Mul, x, y); }
    static Op f64Div(ValueId x, ValueId y) { return binary(OpKind::F64Div, x, y); }
    static Op f64Mod(ValueId x, ValueId y) { return binary(OpKind::F64Mod, x, y); }
    static Op f64Neg(ValueId x) { return unary(OpKind::F64Neg, x); }
    static Op f64Abs(ValueId x) { return unary(OpKind::F64Abs, x); }
    static Op f64Floor(ValueId x) { return unary(OpKind::F64Floor, x); }
    static Op f64Ceil(ValueId x) { return unary(OpKind::F64Ceil, x); }
    static Op f64Round(ValueId x) { return unary(OpKind::F64Round, x); }
    static Op f64Sqrt(ValueId x) { return unary(OpKind::F64Sqrt, x); }
    static Op f64Sin(ValueId x) { return unary(OpKind::F64Sin, x); }
    static Op f64Cos(ValueId x) { return unary(OpKind::F64Cos, x); }
    static Op f64Tan(ValueId x) { return unary(OpKind::F64Tan, x); }
    static Op f64Asin(ValueId x) { return unary(OpKind::F64Asin, x); }
    static Op f64Acos(ValueId x) { return unary(OpKind::F64Acos, x); }
    static Op f64Atan(ValueId x) { return unary(OpKind::F64Atan, x); }
    static Op f64Ln(ValueId x) { return unary(OpKind::F64Ln, x); }
    static Op f64Log10(ValueId x) { return unary(OpKind::F64Log10, x); }
    static Op f64Exp(ValueId x) { return unary(OpKind::F64Exp, x); }
    static Op f64Pow10(ValueId x) { return unary(OpKind::F64Pow10, x); }
    static Op f64Eq(ValueId x, ValueId y) { return binary(OpKind::F64Eq, x, y); }
    static Op f64Lt(ValueId x, ValueId y) { return binary(OpKind::F64Lt, x, y); }
    static Op f64Gt(ValueId x, ValueId y) { return binary(OpKind::F64Gt, x, y); }

    static Op i64Add(ValueId x, ValueId y) { return binary(OpKind::I64Add, x, y); }
    static Op i64Sub(ValueId x, ValueId y) { return binary(OpKind::I64Sub, x, y); }
    static Op i64Mul(ValueId x, ValueId y) { return binary(OpKind::I64Mul, x, y); }
    static Op i64Eq(ValueId x, ValueId y) { return binary(OpKind::I64Eq, x, y); }
    static Op i64Lt(ValueId x, ValueId y) { return binary(OpKind::I64Lt, x, y); }
    static Op i64Gt(ValueId x, ValueId y) { return binary(OpKind::I64Gt, x, y); }
    static Op i64ToF64(ValueId x) { return unary(OpKind::I64ToF64, x); }
    static Op f64ToI64(ValueId x) { return unary(OpKind::F64ToI64, x); }

    static Op boolNot(ValueId x) { return unary(OpKind::BoolNot, x); }
    static Op boolAnd(ValueId x, ValueId y) { return binary(OpKind::BoolAnd, x, y); }
    static Op boolOr(ValueId x, ValueId y) { return binary(OpKind::BoolOr, x, y); }

    static Op varGet(VarId v) { Op o(OpKind::VarGet); o.var = v; return o; }
    static Op varGetF64(VarId v) { Op o(OpKind::VarGetF64); o.var = v; return o; }
    static Op varSet(VarId v, ValueId val) { Op o(OpKind::VarSet); o.var = v; o.value = val; return o; }
    static Op varSetF64(VarId v, ValueId val) { Op o(OpKind::VarSetF64); o.var = v; o.value = val; return o; }

    static Op listGet(ListId l, ValueId idx) { Op o(OpKind::ListGet); o.list = l; o.index = idx; return o; }
    static Op listGetF64(ListId l, ValueId idx) { Op o(OpKind::ListGetF64); o.list = l; o.index = idx; return o; }
    static Op listReplace(ListId l, ValueId idx, ValueId val) { Op o(OpKind::ListReplace); o.list = l; o.index = idx; o.value = val; return o; }
    static Op listReplaceF64(ListId l, ValueId idx, ValueId val) { Op o(OpKind::ListReplaceF64); o.list = l; o.index = idx; o.value = val; return o; }
    static Op listPush(ListId l, ValueId val) { Op o(OpKind::ListPush); o.list = l; o.value = val; return o; }
    static Op listInsert(ListId l, ValueId idx, ValueId val) { Op o(OpKind::ListInsert); o.list = l; o.index = idx; o.value = val; return o; }
    static Op listDelete(ListId l, ValueId idx) { Op o(OpKind::ListDelete); o.list = l; o.index = idx; return o; }
    static Op listDeleteAll(ListId l) { Op o(OpKind::ListDeleteAll); o.list = l; return o; }
    static Op listLen(ListId l) { Op o(OpKind::ListLen); o.list = l; return o; }
    static Op listIndexOf(ListId l, ValueId it) { Op o(OpKind::ListIndexOf); o.list = l; o.item = it; return o; }
    static Op listContains(ListId l, ValueId it) { Op o(OpKind::ListContains); o.list = l; o.item = it; return o; }
    static Op listContents(ListId l) { Op o(OpKind::ListContents); o.list = l; return o; }

    static Op listZip(ListId d, ListId l, ListId r, ListBinOp bop, ValueId length) {
        Op o(OpKind::ListZip); o.dst = d; o.lhs = l; o.rhs = r; o.listBinOp = bop; o.len = length; return o;
    }
    static Op listMapScalar(ListId d, ListId s, ValueId scal, ListBinOp bop, ValueId length) {
        Op o(OpKind::ListMapScalar); o.dst = d; o.src = s; o.scalar = scal; o.listBinOp = bop; o.len = length; return o;
    }

    static Op ctrlIf(ValueId c, Box<Region> thenRegion) {
        Op o(OpKind::CtrlIf); o.cond = c; o.thenRegion = std::move(thenRegion); return o;
    }
    static Op ctrlIf(ValueId c, Box<Region> thenRegion, std::optional<Box<Region>> elseRegion) {
        Op o(OpKind::CtrlIf); o.cond = c; o.thenRegion = std::move(thenRegion);
        o.elseRegion = std::move(elseRegion); return o;
    }
    static Op ctrlRepeat(ValueId cnt, std::vector<ValueId> initArgs, Box<Region> bodyRegion) {
        Op o(OpKind::CtrlRepeat); o.count = cnt; o.initArgs = std::move(initArgs);
        o.body = std::move(bodyRegion); return o;
    }
    static Op ctrlForEach(VarId v, ValueId cnt, std::vector<ValueId> initArgs, Box<Region> bodyRegion) {
        Op o(OpKind::CtrlForEach); o.var = v; o.count = cnt; o.initArgs = std::move(initArgs);
        o.body = std::move(bodyRegion); return o;
    }
    static Op ctrlWhile(std::vector<ValueId> initArgs, Box<Region> cond, Box<Region> bodyReg) {
        Op o(OpKind::CtrlWhile); o.initArgs = std::move(initArgs);
        o.condRegion = std::move(cond); o.bodyRegion = std::move(bodyReg); return o;
    }
    static Op ctrlForever(std::vector<ValueId> initArgs, Box<Region> bodyRegion) {
        Op o(OpKind::CtrlForever); o.initArgs = std::move(initArgs); o.body = std::move(bodyRegion); return o;
    }
    static Op ctrlYieldValues(std::vector<ValueId> vals) { Op o(OpKind::CtrlYieldValues); o.values = std::move(vals); return o; }
    static Op ctrlContinue(std::vector<ValueId> vals) { Op o(OpKind::CtrlContinue); o.values = std::move(vals); return o; }
    static Op ctrlCall(ProcId p, std::vector<ValueId> callArgs) { Op o(OpKind::CtrlCall); o.procId = p; o.args = std::move(callArgs); return o; }
    static Op ctrlReturn(std::optional<ValueId> v) { Op o(OpKind::CtrlReturn); o.returnValue = v; return o; }
    static Op ctrlReturn(ValueId v) { Op o(OpKind::CtrlReturn); o.returnValue = v; return o; }
    static Op ctrlStop(StopKind k) { Op o(OpKind::CtrlStop); o.stopKind = k; return o; }

    static Op makeYield(YieldKind y) { Op o(OpKind::Yield); o.yieldKind = y; return o; }
    static Op yieldOp(YieldKind y) { return makeYield(y); }

    static Op host(HostOp h, std::vector<ValueId> hostArgs) {
        Op o(OpKind::Host); o.hostOp = h; o.args = std::move(hostArgs); return o;
    }
    static Op extCall(StrId code, std::vector<ValueId> callArgs,
                      std::vector<std::pair<StrId, StrId>> extFields = {}) {
        Op o(OpKind::ExtCall); o.opcode = code; o.args = std::move(callArgs);
        o.fields = std::move(extFields); return o;
    }
    static Op hostCall(StrId name, std::vector<ValueId> callArgs) {
        Op o(OpKind::HostCall); o.nameId = name; o.args = std::move(callArgs); return o;
    }

    EffectMask defaultEffects() const;
    std::vector<ValueId> uses() const;
    std::vector<ValueId> directUses() const;

    bool operator==(const Op& o) const {
        return kind == o.kind && f64Value == o.f64Value && i64Value == o.i64Value &&
               boolValue == o.boolValue && strValue == o.strValue && a == o.a && b == o.b &&
               var == o.var && value == o.value && list == o.list && index == o.index &&
               item == o.item && dst == o.dst && lhs == o.lhs && rhs == o.rhs &&
               src == o.src && listBinOp == o.listBinOp && len == o.len &&
               scalar == o.scalar && cond == o.cond && count == o.count &&
               initArgs == o.initArgs && body == o.body && thenRegion == o.thenRegion &&
               elseRegion == o.elseRegion && condRegion == o.condRegion &&
               bodyRegion == o.bodyRegion && values == o.values && procId == o.procId &&
               args == o.args && returnValue == o.returnValue && stopKind == o.stopKind &&
               yieldKind == o.yieldKind && hostOp == o.hostOp && opcode == o.opcode &&
               nameId == o.nameId && fields == o.fields;
    }
    bool operator!=(const Op& o) const { return !(*this == o); }
};

struct BlockParam {
    ValueId id = 0;
    ValType ty = ValType::Any;
    TypeMask mask{};

    bool operator==(const BlockParam& o) const {
        return id == o.id && ty == o.ty && mask == o.mask;
    }
    bool operator!=(const BlockParam& o) const { return !(*this == o); }
};

struct OpResult {
    ValueId id = 0;
    ValType ty = ValType::Any;
    TypeMask mask{};

    bool operator==(const OpResult& o) const {
        return id == o.id && ty == o.ty && mask == o.mask;
    }
    bool operator!=(const OpResult& o) const { return !(*this == o); }
};

struct OpNode {
    Op op;
    std::vector<OpResult> results;
    EffectMask effects{};
    std::optional<SourceRef> source;

    OpNode() = default;
    OpNode(Op o, std::vector<OpResult> res, EffectMask eff = EffectMask::PURE,
           std::optional<SourceRef> src = std::nullopt)
        : op(std::move(o)), results(std::move(res)), effects(eff), source(std::move(src)) {}

    static OpNode make(Op o, std::vector<OpResult> res) {
        EffectMask eff = o.defaultEffects();
        return OpNode(std::move(o), std::move(res), eff);
    }
    static OpNode single(Op o, ValueId id, ValType ty, TypeMask mask) {
        return make(std::move(o), {OpResult{id, ty, mask}});
    }
    static OpNode makeVoid(Op o) { return make(std::move(o), {}); }
    static OpNode voidNode(Op o) { return makeVoid(std::move(o)); }

    OpNode withSource(std::optional<SourceRef> src) const {
        OpNode copy = *this;
        copy.source = std::move(src);
        return copy;
    }

    bool operator==(const OpNode& o) const {
        return op == o.op && results == o.results && effects == o.effects &&
               source == o.source;
    }
    bool operator!=(const OpNode& o) const { return !(*this == o); }
};

struct Region {
    std::vector<BlockParam> params;
    std::vector<OpNode> ops;

    Region clone() const { return *this; }

    bool operator==(const Region& o) const { return params == o.params && ops == o.ops; }
    bool operator!=(const Region& o) const { return !(*this == o); }
};

inline Region cloneRegion(const Region& region) { return region; }
inline Box<Region> boxRegion(Region region) { return Box<Region>(std::move(region)); }

struct ScratchMetadata {
    std::vector<JsonValue> monitors;
    std::vector<std::string> extensions;
    JsonValue meta;

    bool operator==(const ScratchMetadata& o) const {
        return monitors == o.monitors && extensions == o.extensions && meta == o.meta;
    }
    bool operator!=(const ScratchMetadata& o) const { return !(*this == o); }
};

struct BroadcastDecl {
    uint32_t id = 0;
    StrId name = 0;

    bool operator==(const BroadcastDecl& o) const { return id == o.id && name == o.name; }
    bool operator!=(const BroadcastDecl& o) const { return !(*this == o); }
};

struct VarDecl {
    VarId id = 0;
    std::string scratchId;
    std::string name;
    VariableScope scope = VariableScope::Global;
    double initialNumber = 0.0;
    VarFacts facts{};

    bool operator==(const VarDecl& o) const {
        return id == o.id && scratchId == o.scratchId && name == o.name &&
               scope == o.scope && initialNumber == o.initialNumber && facts == o.facts;
    }
    bool operator!=(const VarDecl& o) const { return !(*this == o); }
};

struct ListDecl {
    ListId id = 0;
    std::string scratchId;
    std::string name;
    VariableScope scope = VariableScope::Global;
    std::vector<double> initialNumbers;
    ListFacts facts{};

    bool operator==(const ListDecl& o) const {
        return id == o.id && scratchId == o.scratchId && name == o.name &&
               scope == o.scope && initialNumbers == o.initialNumbers && facts == o.facts;
    }
    bool operator!=(const ListDecl& o) const { return !(*this == o); }
};

struct Script {
    uint32_t id = 0;
    HatKind hat;
    bool restartExisting = false;
    bool edgeActivated = false;
    bool singleSpawn = false;
    bool warp = false;
    bool mayYield = false;
    Region body;
    std::optional<SourceRef> source;

    bool operator==(const Script& o) const {
        return id == o.id && hat == o.hat && restartExisting == o.restartExisting &&
               edgeActivated == o.edgeActivated && singleSpawn == o.singleSpawn &&
               warp == o.warp && mayYield == o.mayYield && body == o.body &&
               source == o.source;
    }
    bool operator!=(const Script& o) const { return !(*this == o); }
};

struct Procedure {
    ProcId id = 0;
    StrId proccode = 0;
    bool warp = false;
    bool mayYield = false;
    bool isRecursive = false;
    std::vector<BlockParam> params;
    std::optional<ValType> returnType;
    EffectMask effects{};
    Region body;

    bool operator==(const Procedure& o) const {
        return id == o.id && proccode == o.proccode && warp == o.warp &&
               mayYield == o.mayYield && isRecursive == o.isRecursive &&
               params == o.params && returnType == o.returnType &&
               effects == o.effects && body == o.body;
    }
    bool operator!=(const Procedure& o) const { return !(*this == o); }
};

struct Target {
    uint32_t id = 0;
    TargetKind kind = TargetKind::Sprite;
    std::string name;
    std::vector<VarDecl> variables;
    std::vector<ListDecl> lists;
    std::vector<Procedure> procedures;
    std::vector<Script> scripts;

    bool operator==(const Target& o) const {
        return id == o.id && kind == o.kind && name == o.name &&
               variables == o.variables && lists == o.lists &&
               procedures == o.procedures && scripts == o.scripts;
    }
    bool operator!=(const Target& o) const { return !(*this == o); }
};

struct Module {
    uint32_t schemaVersion = 2;
    std::string name;
    std::vector<std::string> features;
    std::vector<std::string> strings;
    std::vector<BroadcastDecl> broadcasts;
    std::vector<Target> targets;
    std::optional<ScratchMetadata> scratchMeta;

    Module() = default;

    static Module empty(std::string moduleName) {
        Module m;
        m.schemaVersion = 2;
        m.name = std::move(moduleName);
        return m;
    }
    StrId internString(std::string_view s) {
        for (size_t i = 0; i < strings.size(); ++i) {
            if (strings[i] == s) return static_cast<StrId>(i);
        }
        StrId id = static_cast<StrId>(strings.size());
        strings.emplace_back(s);
        return id;
    }
    StrId intern_string(std::string_view s) { return internString(s); }
    StrId internStr(std::string_view s) { return internString(s); }

    const std::string& stringAt(StrId id) const {
        static const std::string kInvalid = "<invalid-str>";
        return static_cast<size_t>(id) < strings.size() ? strings[id] : kInvalid;
    }
    const std::string& getString(StrId id) const { return stringAt(id); }
    const std::string& strAt(StrId id) const { return stringAt(id); }

    void addFeature(std::string feat) {
        for (const std::string& f : features) {
            if (f == feat) return;
        }
        features.push_back(std::move(feat));
    }
    void add_feature(std::string feat) { addFeature(std::move(feat)); }

    bool operator==(const Module& o) const {
        return schemaVersion == o.schemaVersion && name == o.name &&
               features == o.features && strings == o.strings &&
               broadcasts == o.broadcasts && targets == o.targets &&
               scratchMeta == o.scratchMeta;
    }
    bool operator!=(const Module& o) const { return !(*this == o); }
};

// ---------- 効果・使用ユーティリティ ----------

EffectMask opDefaultEffects(const Op& op);
EffectMask regionEffects(const Region& region);
EffectMask regionEffects(const Box<Region>& region);

/// op が直接参照する ValueId（ネストした Region 内は含まない、その場の欄のみ）。
std::vector<ValueId> opDirectUses(const Op& op);
/// op が参照する ValueId（ネストした Region 内も再帰的に含む）。
std::vector<ValueId> opUses(const Op& op);
std::vector<ValueId> regionUses(const Region& region);

void remapOpUses(Op& op, const std::function<ValueId(ValueId)>& f);
void remapOpUses(Op& op, const std::unordered_map<ValueId, ValueId>& mapping);
void remapRegionUses(Region& region, const std::function<ValueId(ValueId)>& f);

// ---------- Schema v2 JSON ラウンドトリップ ----------

JsonValue moduleToJson(const Module& module);
std::optional<Module> moduleFromJson(const JsonValue& json, std::string* err = nullptr);
bool moduleFromJson(const JsonValue& json, Module& out, std::string* err = nullptr);

inline JsonValue toJson(const Module& module) { return moduleToJson(module); }

} // namespace xyo::mir
