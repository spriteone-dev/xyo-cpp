#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "ast.hpp"
#include "xyo_render/render.hpp"

namespace xyo::render {

std::string stringifyNode(const Node& node, std::string_view extras = "");
void translateNode(Node& node, const Language& targetLang, bool isShallow = false);

} // namespace xyo::render
