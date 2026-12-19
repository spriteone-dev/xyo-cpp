#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace xyo::render {

// Text measurement callback: (text, fontSpec, isScratch2) -> pixel width
using TextMeasureFn = std::function<double(std::string_view text, std::string_view font, bool scratch2)>;

struct ParseOptions {
  bool inlineMode = false;
  std::vector<std::string> languages = {"en"};
};

struct RenderOptions {
  // Supported styles: "scratch3", "scratch3-high-contrast", "scratch2", "xyo"
  std::string style = "scratch3";
  double scale = 1.0;
  bool inlineMode = false;
  bool includeStyle = true;
  std::vector<std::string> languages = {"en"};
};

struct RenderResult {
  std::string svg;
  double width = 0.0;
  double height = 0.0;
};

struct Document;

// Language management
bool loadLanguageJson(std::string_view code, std::string_view jsonText, std::string* errorOut = nullptr);
bool hasLanguage(std::string_view code);
std::vector<std::string> loadedLanguageCodes();

// Core scratchblocks-compatible pipeline
std::shared_ptr<Document> parse(std::string_view code, const ParseOptions& options = {});
std::string stringify(const Document& doc);
bool translate(Document& doc, std::string_view targetLangCode);
std::string documentToJson(const Document& doc);
std::shared_ptr<Document> documentFromJson(std::string_view jsonText, std::string* errorOut = nullptr);

// SVG rendering (scratch3 / scratch3-high-contrast / scratch2 / xyo)
RenderResult renderDocument(const Document& doc, const RenderOptions& options = {}, const TextMeasureFn& measureFn = nullptr);
RenderResult renderCode(std::string_view code, const RenderOptions& options = {}, const TextMeasureFn& measureFn = nullptr);

// Style CSS helpers
std::string_view styleCss(std::string_view styleName);

// Astro monochrome geometry compatibility API (100% compatible with apps/web/src/components/scratchGeometry.ts)
std::string astroBlockPath(std::string_view kind, double width, double height, double headHeight = 46.0);
std::string astroTranslatePath(std::string_view path, double dx, double dy);

} // namespace xyo::render
