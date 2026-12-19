// xyo-cpp: packages/optimizer の sb3_rewrite への薄い転送ヘッダ。
// 実体は packages/optimizer/src/sb3_rewrite.cpp（xyo::optimizer）に完全移行済み。
#pragma once

#include <xyo_optimizer/sb3_rewrite.hpp>

namespace xyo {

using ::xyo::optimizer::Sb3RewriteOptions;
using ::xyo::optimizer::Sb3RewriteStats;
using ::xyo::optimizer::Sb3RewriteResult;
using ::xyo::optimizer::defaultOptimizeOptions;
using ::xyo::optimizer::rewriteSb3;
using ::xyo::optimizer::rewriteSb3File;

} // namespace xyo
