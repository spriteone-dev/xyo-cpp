// xyo-cpp: packages/optimizer の sb3_minify への薄い転送ヘッダ。
// 実体は packages/optimizer/src/sb3_minify.cpp（xyo::optimizer）に完全移行済み。
#pragma once

#include <xyo_optimizer/sb3_minify.hpp>

namespace xyo {

using ::xyo::optimizer::Sb3MinifyOptions;
using ::xyo::optimizer::Sb3MinifyStats;
using ::xyo::optimizer::Sb3MinifyResult;
using ::xyo::optimizer::minifySb3;
using ::xyo::optimizer::minifySb3File;

} // namespace xyo
