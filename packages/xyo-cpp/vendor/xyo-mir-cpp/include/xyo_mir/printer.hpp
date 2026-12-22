// xyo-mir: 人間可読 MIR プリンタ（Rust `src/printer/mod.rs` の移植）。
#pragma once

#include <string>

#include "xyo_mir/mir.hpp"

namespace xyo::mir {

/// モジュールを Rust 版プリンタと同形式のテキストへ変換する（一方向）。
std::string printModule(const Module& module);

} // namespace xyo::mir
