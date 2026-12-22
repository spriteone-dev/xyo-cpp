// xyo-mir: 純粋な Scratch / ECMAScript 型変換・演算セマンティクス（GC 非依存）。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace xyo::mir::cast {

struct ScratchVal {
    std::variant<double, std::string, bool> v;

    static ScratchVal number(double d) { return ScratchVal{d}; }
    static ScratchVal string(std::string s) { return ScratchVal{std::move(s)}; }
    static ScratchVal boolean(bool b) { return ScratchVal{b}; }

    bool isNumber() const { return std::holds_alternative<double>(v); }
    bool isString() const { return std::holds_alternative<std::string>(v); }
    bool isBool() const { return std::holds_alternative<bool>(v); }

    double asNumber() const { return std::get<double>(v); }
    const std::string& asString() const { return std::get<std::string>(v); }
    bool asBool() const { return std::get<bool>(v); }
};

/// ECMAScript 準拠の文字列→数値変換（hex/bin/oct/Infinity/trim 対応）。失敗は NaN。
double parseEsNumber(std::string_view s);

/// Scratch の数値変換（NaN はそのまま返す）。
double toNumberOrNaN(const ScratchVal& v);

/// Scratch の数値変換（NaN は 0.0 に潰す）。
double toNumber(const ScratchVal& v);

/// Scratch の真偽値変換（"", "0", "false"(大小文字無視), 0, -0, NaN → false）。
bool toBoolean(const ScratchVal& v);

/// Scratch の文字列変換（数値を JS 形式文字列へ）。
std::string numberToString(double n);
std::string toString(const ScratchVal& v);

/// Scratch の比較（両方が数値または数値解釈可能かつ非空白文字列なら数値比較、そうでなければ小文字辞書順）。
/// 戻り値: <0 (a<b), 0 (a==b), >0 (a>b)
int compare(const ScratchVal& a, const ScratchVal& b);

/// Scratch の剰余（常に除数 b と同符号、b==0 で NaN）。
double scratchMod(double a, double b);

/// Scratch の度数法三角関数（sin/cos/tan、90度等の特殊値を厳密化）。
double scratchSin(double deg);
double scratchCos(double deg);
double scratchTan(double deg);

/// JS Math.round(x)（半整数は +∞ 方向へ丸める）。
double jsRound(double x);

/// x が signed 32-bit 整数として厳密表現可能か。
bool intExactOk(double x);

} // namespace xyo::mir::cast
