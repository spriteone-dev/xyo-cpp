// xyo-mir: SB3 project -> MIR lowering (Rust `src/lower/sb3_to_ir.rs` の移植).
#pragma once

#include <optional>
#include <string>

#include "xyo_mir/ext.hpp"
#include "xyo_mir/mir.hpp"
#include "xyo_mir/sb3_parser.hpp"

namespace xyo::mir {

std::optional<Module> lowerProject(const Sb3Project& project, std::string* err = nullptr);
std::optional<Module> lowerProjectWithExtensions(const Sb3Project& project,
                                                  const ExtensionRegistry& registry,
                                                  std::string* err = nullptr);

} // namespace xyo::mir
