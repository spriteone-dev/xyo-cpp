#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "xyo_render/render.hpp"

int main(int argc, char** argv) {
  xyo::render::RenderOptions opts;
  opts.style = "scratch3";
  opts.scale = 1.0;
  bool emitJson = false;
  bool emitStringify = false;
  std::string translateTo;
  std::string inputFile;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--style" && i + 1 < argc) {
      opts.style = argv[++i];
    } else if (arg == "--scale" && i + 1 < argc) {
      opts.scale = std::stod(argv[++i]);
    } else if (arg == "--inline") {
      opts.inlineMode = true;
    } else if (arg == "--no-style") {
      opts.includeStyle = false;
    } else if (arg == "--json") {
      emitJson = true;
    } else if (arg == "--stringify") {
      emitStringify = true;
    } else if (arg == "--translate" && i + 1 < argc) {
      translateTo = argv[++i];
    } else if (arg == "--lang" && i + 2 < argc) {
      std::string code = argv[++i];
      std::string path = argv[++i];
      std::ifstream ifs(path);
      if (!ifs) {
        std::cerr << "Failed to open locale file: " << path << "\n";
        return 1;
      }
      std::ostringstream ss;
      ss << ifs.rdbuf();
      std::string err;
      if (!xyo::render::loadLanguageJson(code, ss.str(), &err)) {
        std::cerr << "Failed to load locale " << code << ": " << err << "\n";
        return 1;
      }
      opts.languages.push_back(code);
    } else if (arg == "-h" || arg == "--help") {
      std::cout << "Usage: xyo-render [options] [file]\n"
                << "  --style <scratch3|scratch3-high-contrast|scratch2|xyo>\n"
                << "  --scale <number>\n"
                << "  --inline\n"
                << "  --no-style\n"
                << "  --lang <code> <locale.json>\n"
                << "  --translate <code>\n"
                << "  --json | --stringify\n";
      return 0;
    } else {
      inputFile = arg;
    }
  }

  std::string code;
  if (!inputFile.empty()) {
    std::ifstream ifs(inputFile);
    if (!ifs) {
      std::cerr << "Failed to open input file: " << inputFile << "\n";
      return 1;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    code = ss.str();
  } else {
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    code = ss.str();
  }

  xyo::render::ParseOptions po;
  po.inlineMode = opts.inlineMode;
  po.languages = opts.languages;
  auto doc = xyo::render::parse(code, po);

  if (!translateTo.empty()) {
    if (!xyo::render::translate(*doc, translateTo)) {
      std::cerr << "Unknown target language: " << translateTo << "\n";
      return 1;
    }
  }

  if (emitJson) {
    std::cout << xyo::render::documentToJson(*doc) << "\n";
  } else if (emitStringify) {
    std::cout << xyo::render::stringify(*doc) << "\n";
  } else {
    auto res = xyo::render::renderDocument(*doc, opts);
    std::cout << res.svg << "\n";
  }
  return 0;
}
