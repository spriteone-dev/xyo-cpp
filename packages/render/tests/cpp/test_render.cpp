#include <cassert>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "ast.hpp"
#include "xyo_render/c_api.h"
#include "xyo_render/render.hpp"

using namespace xyo::render;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const char* msg) {
  if (cond) {
    ++g_pass;
  } else {
    ++g_fail;
    std::cerr << "[FAIL] " << msg << "\n";
  }
}

void checkEq(const std::string& actual, const std::string& expected, const char* msg) {
  if (actual == expected) {
    ++g_pass;
  } else {
    ++g_fail;
    std::cerr << "[FAIL] " << msg << "\n  actual:   [" << actual << "]\n  expected: [" << expected << "]\n";
  }
}

void loadLocale(const std::string& code, const std::string& filename) {
  std::string path = std::string(XYO_RENDER_LOCALES_DIR) + "/" + filename;
  std::ifstream ifs(path);
  check(ifs.good(), ("open locale " + filename).c_str());
  std::ostringstream ss;
  ss << ifs.rdbuf();
  std::string err;
  bool ok = loadLanguageJson(code, ss.str(), &err);
  check(ok, ("load locale " + code + " " + err).c_str());
}

} // namespace

int main() {
  loadLocale("ja", "ja.json");
  loadLocale("de", "de.json");
  loadLocale("ko", "ko.json");

  // 1. Basic parsing & categories
  {
    auto doc = parse("when flag clicked\nrepeat (10)\n  move (10) steps\nend");
    check(doc->scripts.size() == 1, "single script");
    auto& s = doc->scripts[0];
    check(s->blocks.size() == 2, "hat + repeat");
    checkEq(s->blocks[0]->info.shape, "hat", "flag shape");
    checkEq(s->blocks[0]->info.category, "events", "flag category");
    checkEq(s->blocks[0]->info.selector, "whenGreenFlag", "flag selector");
    checkEq(s->blocks[1]->info.shape, "c-block", "repeat shape");
    checkEq(s->blocks[1]->info.category, "control", "repeat category");
  }

  // 2. Disambiguation
  {
    auto d1 = parse("([sqrt v] of (9))");
    checkEq(d1->scripts[0]->blocks[0]->info.category, "operators", "sqrt -> operators");
    auto d2 = parse("([x position v] of [Sprite1 v])");
    checkEq(d2->scripts[0]->blocks[0]->info.category, "sensing", "attr of -> sensing");
    auto d3 = parse("stop [all v]");
    checkEq(d3->scripts[0]->blocks[0]->info.shape, "cap", "stop all -> cap");
    auto d4 = parse("stop [other scripts in sprite v]");
    checkEq(d4->scripts[0]->blocks[0]->info.shape, "stack", "stop osis -> stack");
  }

  // 3. Translation (en -> de -> en, en -> ja)
  {
    auto doc = parse("go [back v] (1) layers");
    check(translate(*doc, "de"), "translate en->de");
    checkEq(stringify(*doc), "gehe (1) Ebenen [back v]", "reorder args en->de");
    check(translate(*doc, "en"), "translate de->en");
    checkEq(stringify(*doc), "go [back v] (1) layers", "reorder args de->en");
  }
  {
    auto doc = parse("when flag clicked");
    check(translate(*doc, "ja"), "translate flag en->ja");
    checkEq(stringify(*doc), "緑の旗が押されたとき", "flag ja alias");
  }
  {
    auto doc = parse("if <mouse down?> then");
    check(translate(*doc, "ko"), "translate en->ko");
    checkEq(stringify(*doc), "만약 <마우스를 클릭했는가?> \\(이\\)라면\nend", "escape parens in ko");
  }

  // 4. SVG rendering in all 4 styles
  const char* sample = "when flag clicked\nrepeat (10)\n  change [counter v] by (1)\nend\nstop [all v]";
  for (const char* style : {"scratch3", "scratch3-high-contrast", "scratch2", "xyo"}) {
    RenderOptions ro;
    ro.style = style;
    auto res = renderCode(sample, ro);
    check(res.width > 50.0 && res.height > 50.0, (std::string("size positive for ") + style).c_str());
    check(res.svg.find("<svg") == 0, (std::string("starts with <svg for ") + style).c_str());
    check(res.svg.find("</svg>") != std::string::npos, (std::string("ends with </svg> for ") + style).c_str());
  }

  // 5. Astro scratchGeometry compatibility
  {
    std::string p1 = astroBlockPath("hat", 240, 60);
    check(p1.find("M1 22C16 1 46 -2 74 12H235") == 0, "astro hat path prefix");
    std::string p2 = astroBlockPath("field", 100, 30);
    checkEq(p2, "M6 1H94Q99 1 99 6V24Q99 29 94 29H6Q1 29 1 24V6Q1 1 6 1Z", "astro field path exact");
    std::string p3 = astroTranslatePath("M5 1H18V10Z", 10, 20);
    checkEq(p3, "M 15 21 H 28 V 30 Z", "astro translatePath exact");
  }

  // 6. C API smoke test
  {
    const char* svg = xyo_render_svg("move (10) steps", "scratch3", "en", 1.0, 0, 1);
    check(svg && std::string(svg).find("sb3-motion") != std::string::npos, "c_api scratch3 motion");
    check(xyo_render_last_width() > 0 && xyo_render_last_height() > 0, "c_api dims");
  }

  std::cout << "C++ tests: " << g_pass << " passed, " << g_fail << " failed\n";
  return g_fail == 0 ? 0 : 1;
}
