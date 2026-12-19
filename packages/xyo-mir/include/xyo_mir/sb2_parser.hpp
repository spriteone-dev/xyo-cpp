// xyo-mir: SB2 (Scratch 2.0 project.json) → 標準化 Sb3Project 変換。
// 規則は packages/xyo-cpp/src/load/sb2.cpp（serialization/sb2.js 移植）と
// sb2_specmap.hpp のテーブルに合わせている。ブロックは SB3 形式
// （inputs = [情報コード, blockId, shadowId?]、fields = [値, id?]）で出す。
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "xyo_mir/json.hpp"
#include "xyo_mir/sb2_specmap.hpp"
#include "xyo_mir/sb3_parser.hpp"

namespace xyo::mir {

/// SB2 (Scratch 2.0) 形式の判定。sb3_parser.hpp でも宣言される同一関数。
/// （raw project.json が objName/children を持ち targets を持たない）
bool isSb2Json(const JsonValue& root);

/// SB2 → 標準化 Sb3Project。ターゲットはステージ先頭、pane 順
/// （indexInLibrary）で並ぶ。ブロック id は "sb2-N" の連番で決定的。
std::optional<Sb3Project> parseSb2Json(const JsonValue& root,
                                       std::string name = "project",
                                       std::string* err = nullptr);

/// parseSb2Json の結果を包む構造化表現（生 JSON も保持する）。
struct Sb2Project {
    std::string name;
    Sb3Project project;
    JsonValue raw_json;
};
using Sb2Parsed = Sb2Project;

std::optional<Sb2Project> parseSb2Project(const JsonValue& root,
                                          std::string name = "project",
                                          std::string* err = nullptr);

/// 旧 opcode の spec を正規化する（sb2.cpp の parseBlock 冒頭相当）。
/// - whenSensorGreaterThan はセンサ名で videoSensing_whenMotionGreaterThan /
///   event_whengreaterthan へ分岐する（block の第2要素がセンサ名）。
/// - call は proccode（block の第2要素）から argMap を動的に生成する。
/// block が nullptr のときは静的テーブルのみで解決する。
/// 戻り値の argMap の文字列は sb2SpecMap() の静的表か、生成物については
/// 呼び出し側が保持する間有効な静的ストレージを指す。
Sb2BlockSpec normalizeSb2OpSpec(const std::string& oldOpcode,
                                const JsonValue* block = nullptr);

/// proccode の %n %s %b を走査して inputN 名の arg spec を生成する
/// （parseProcedureArgMap 相当。先頭要素はダミー）。
std::vector<Sb2ArgSpec> parseSb2ProcedureArgMap(const std::string& procCode);

/// argumentids JSON: ["input0","input1",...]（parseProcedureArgIdsJson 相当）。
std::string sb2ProcedureArgIdsJson(const std::string& procCode);
std::vector<std::string> sb2ProcedureArgIds(const std::string& procCode);

/// 値の JsonValue → SB3 フィールド値（数値/真偽値はそのまま、文字列はそのまま、
/// それ以外は空文字列）。sb2.cpp の toValue/toU16 相当。
JsonValue sb2FieldValue(const JsonValue& v);

} // namespace xyo::mir
