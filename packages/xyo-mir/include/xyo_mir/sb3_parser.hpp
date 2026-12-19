// xyo-mir: SB3 (project.json) 構造化パーサ。
// Rust 版 src/parser/sb3.rs と xyo-cpp/src/load/sb3.cpp の両方をカバーする
// 型付き AST を構築する。ランタイム非依存（AST のみ、実行はしない）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "xyo_mir/json.hpp"
#include "xyo_mir/zip.hpp"

namespace xyo::mir {

struct Sb3Mutation {
    std::string proccode;
    bool warp = false;
    std::vector<std::string> argument_ids;
    std::vector<std::string> argument_names;
    std::vector<std::string> argument_defaults;
    std::string tag_name;
    bool has_next = false;
    JsonObject raw;
};

struct Sb3Block {
    std::string id;
    std::string opcode;
    std::optional<std::string> next;
    std::optional<std::string> parent;
    // SB3 JSON のまま: inputs は [情報コード, blockId, shadowId?] 配列、
    // fields は [値, id?] 配列。
    std::map<std::string, JsonValue> inputs;
    std::map<std::string, JsonValue> fields;
    bool shadow = false;
    bool top_level = false;
    double x = 0.0;
    double y = 0.0;
    std::optional<Sb3Mutation> mutation;
    // Scratch のトップレベル変数/リスト reporter ブロックは JSON 配列
    // [12, name, id, x, y]（data_variable）/ [13, name, id, x, y]
    // （data_listcontents）として blocks に現れる。元の配列をそのまま
    // 保持しつつ（is_top_level_array / top_level_array）、opcode や
    // fields もプリミティブとして復元しておく（sb3.cpp の
    // deserializeInputDesc / directPrimitive と同じ対応）。
    bool is_top_level_array = false;
    JsonArray top_level_array;
};

struct Sb3Variable {
    std::string id;
    std::string name;
    JsonValue value;
    bool is_cloud = false;
};

struct Sb3List {
    std::string id;
    std::string name;
    std::vector<JsonValue> values;
};

struct Sb3Costume {
    std::string name;
    std::string asset_id;
    std::string data_format;
    std::string md5ext;
    double bitmap_resolution = 1.0;
    double rotation_center_x = 0.0;
    double rotation_center_y = 0.0;
};

struct Sb3Sound {
    std::string name;
    std::string asset_id;
    std::string data_format;
    std::string md5ext;
    double rate = 0.0;
    double sample_count = 0.0;
};

struct Sb3Target {
    bool is_stage = false;
    std::string name;
    std::vector<Sb3Variable> variables;
    std::vector<Sb3List> lists;
    std::map<std::string, std::string> broadcasts; // id -> name
    std::map<std::string, Sb3Block> blocks;
    std::map<std::string, JsonValue> comments; // id -> {blockId, x, y, text}
    int current_costume = 0;
    std::vector<Sb3Costume> costumes;
    std::vector<Sb3Sound> sounds;
    double volume = 100.0;
    int layer_order = 0;
    double x = 0.0;
    double y = 0.0;
    double size = 100.0;
    double direction = 90.0;
    bool visible = true;
    bool draggable = false;
    std::string rotation_style = "all around";
    double tempo = 60.0;
    double video_transparency = 50.0;
    std::string video_state = "on";
    std::string text_to_speech_language;
};

/// TurboWarp プロジェクトオプション。ステージ（またはスプライト）の
/// コメント中の ` // _twconfig_` で終わる行の JSON から読む
/// （xyo-cpp/src/load/sb3.cpp の applyTwProjectOptions と同規則）。
/// 最初に見つかった設定コメントだけが有効。
struct Sb3TwOptions {
    std::optional<double> framerate;
    std::optional<bool> turbo;
    std::optional<int> width;
    std::optional<int> height;
    std::optional<bool> hqpen;
    std::optional<bool> remove_limits;
    std::optional<bool> interpolation;
    std::optional<bool> infinite_clones;
    std::optional<bool> fencing;
    std::optional<bool> misc_limits;
    std::optional<double> max_clones;
};

struct Sb3Project {
    std::string name;
    std::vector<Sb3Target> targets;
    std::vector<JsonValue> monitors;
    std::vector<std::string> extensions;
    JsonObject extension_urls;
    JsonObject extension_storage;
    JsonValue meta;
    Sb3TwOptions tw_options;
    JsonValue raw_json;
};

/// SB2 (Scratch 2.0) 形式の判定: "objName" か "children" を持ち
/// "targets" を持たないこと。定義は sb2_parser.cpp。
/// parseSb3Bytes / parseSb3Json は SB2 を検出すると sb2_parser の
/// parseSb2Json へ委譲する。
bool isSb2Json(const JsonValue& root);

std::optional<Sb3Project> parseSb3Json(const JsonValue& root,
                                       std::string name = "project",
                                       std::string* err = nullptr);
std::optional<Sb3Project> parseSb3JsonText(std::string_view text,
                                           std::string name = "project",
                                           std::string* err = nullptr);
/// ZIP コンテナ（project.json を含む .sb3）と生 JSON バイト列の両対応。
/// SB2 形式なら parseSb2Json へ委譲する。
/// outZip を渡す場合、ZipReader は data を参照するので data は
/// ZipReader の生存期間中保持すること。
std::optional<Sb3Project> parseSb3Bytes(const uint8_t* data, size_t size,
                                        std::string name = "project",
                                        ZipReader* outZip = nullptr,
                                        std::string* err = nullptr);
std::optional<Sb3Project> parseSb3File(const std::string& path,
                                       std::string* err = nullptr);

/// data が ZIP なら project.json の中身を、そうでなければ data そのものを
/// JSON テキストとして outJsonText に出す。
bool extractProjectJsonFromBytes(const uint8_t* data, size_t size,
                                 std::string& outJsonText,
                                 bool* wasZip = nullptr,
                                 std::string* err = nullptr);

} // namespace xyo::mir
