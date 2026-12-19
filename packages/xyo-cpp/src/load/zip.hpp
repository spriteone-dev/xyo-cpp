// xyo-cpp: ZIP リーダ/ライタは packages/xyo-mir の実装へ委譲する薄い転送ヘッダ。
#pragma once

#include <xyo_mir/zip.hpp>

namespace xyo {

using ::xyo::mir::ZipEntry;
using ::xyo::mir::ZipReader;
using ::xyo::mir::ZipWriter;
using ::xyo::mir::zipShouldCompress;

} // namespace xyo
