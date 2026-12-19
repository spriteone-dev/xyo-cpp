// xyo-cpp: JSON DOM は packages/xyo-mir の実装へ委譲する薄い転送ヘッダ。
#pragma once

#include <xyo_mir/json.hpp>

namespace xyo {

using ::xyo::mir::JsonArray;
using ::xyo::mir::JsonObject;
using ::xyo::mir::JsonValue;
using ::xyo::mir::jsonParse;
using ::xyo::mir::jsonStringify;
using ::xyo::mir::jsonStringifyPretty;

} // namespace xyo
