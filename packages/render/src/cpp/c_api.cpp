#include "xyo_render/c_api.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "json.hpp"
#include "xyo_render/render.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define XYO_KEEP EMSCRIPTEN_KEEPALIVE
#else
#define XYO_KEEP
#endif

namespace {

thread_local std::string g_resultBuf;
thread_local std::string g_errorBuf;
thread_local double g_lastWidth = 0.0;
thread_local double g_lastHeight = 0.0;
xyo_measure_text_fn g_measureCb = nullptr;

std::vector<std::string> splitCsv(const char* csv) {
  std::vector<std::string> out;
  if (!csv || !*csv) {
    out.push_back("en");
    return out;
  }
  std::string_view sv(csv);
  std::size_t start = 0;
  while (start <= sv.size()) {
    std::size_t comma = sv.find(',', start);
    std::string_view part =
        (comma == std::string_view::npos) ? sv.substr(start) : sv.substr(start, comma - start);
    while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
    while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
    if (!part.empty()) out.emplace_back(part);
    if (comma == std::string_view::npos) break;
    start = comma + 1;
  }
  if (out.empty()) out.push_back("en");
  return out;
}

xyo::render::TextMeasureFn activeMeasureFn() {
  if (!g_measureCb) return nullptr;
  auto cb = g_measureCb;
  return [cb](std::string_view text, std::string_view font, bool isScratch2) -> double {
    return cb(text.data(), text.size(), font.data(), font.size(), isScratch2 ? 1 : 0);
  };
}

} // namespace

extern "C" {

XYO_KEEP void xyo_render_set_measure_cb(xyo_measure_text_fn cb) {
  g_measureCb = cb;
}

XYO_KEEP int xyo_render_load_language(const char* code, const char* json) {
  g_errorBuf.clear();
  if (!code || !json) {
    g_errorBuf = "Null code or json";
    return 0;
  }
  std::string err;
  bool ok = xyo::render::loadLanguageJson(code, json, &err);
  if (!ok) g_errorBuf = err;
  return ok ? 1 : 0;
}

XYO_KEEP int xyo_render_has_language(const char* code) {
  if (!code) return 0;
  return xyo::render::hasLanguage(code) ? 1 : 0;
}

XYO_KEEP const char* xyo_render_list_languages_json(void) {
  auto codes = xyo::render::loadedLanguageCodes();
  xyo::render::json::Value arr = xyo::render::json::Value::array();
  for (const auto& c : codes) arr.push(xyo::render::json::Value::string(c));
  g_resultBuf = xyo::render::json::stringify(arr);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_parse_json(const char* code, const char* langs_csv, int inline_mode) {
  g_errorBuf.clear();
  xyo::render::ParseOptions opts;
  opts.inlineMode = (inline_mode != 0);
  opts.languages = splitCsv(langs_csv);
  auto doc = xyo::render::parse(code ? code : "", opts);
  g_resultBuf = xyo::render::documentToJson(*doc);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_stringify(const char* code, const char* langs_csv, int inline_mode) {
  g_errorBuf.clear();
  xyo::render::ParseOptions opts;
  opts.inlineMode = (inline_mode != 0);
  opts.languages = splitCsv(langs_csv);
  auto doc = xyo::render::parse(code ? code : "", opts);
  g_resultBuf = xyo::render::stringify(*doc);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_translate(
    const char* code, const char* langs_csv, const char* target_lang, int inline_mode) {
  g_errorBuf.clear();
  xyo::render::ParseOptions opts;
  opts.inlineMode = (inline_mode != 0);
  opts.languages = splitCsv(langs_csv);
  auto doc = xyo::render::parse(code ? code : "", opts);
  if (target_lang && *target_lang) {
    if (!xyo::render::translate(*doc, target_lang)) {
      g_errorBuf = std::string("Unknown language: ") + target_lang;
    }
  }
  g_resultBuf = xyo::render::stringify(*doc);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_translate_json(
    const char* code, const char* langs_csv, const char* target_lang, int inline_mode) {
  g_errorBuf.clear();
  xyo::render::ParseOptions opts;
  opts.inlineMode = (inline_mode != 0);
  opts.languages = splitCsv(langs_csv);
  auto doc = xyo::render::parse(code ? code : "", opts);
  if (target_lang && *target_lang) {
    if (!xyo::render::translate(*doc, target_lang)) {
      g_errorBuf = std::string("Unknown language: ") + target_lang;
    }
  }
  g_resultBuf = xyo::render::documentToJson(*doc);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_doc_json_stringify(const char* doc_json) {
  g_errorBuf.clear();
  std::string err;
  auto doc = xyo::render::documentFromJson(doc_json ? doc_json : "{}", &err);
  if (!doc) {
    g_errorBuf = err;
    g_resultBuf.clear();
    return g_resultBuf.c_str();
  }
  g_resultBuf = xyo::render::stringify(*doc);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_doc_json_translate(const char* doc_json, const char* target_lang) {
  g_errorBuf.clear();
  std::string err;
  auto doc = xyo::render::documentFromJson(doc_json ? doc_json : "{}", &err);
  if (!doc) {
    g_errorBuf = err;
    g_resultBuf.clear();
    return g_resultBuf.c_str();
  }
  if (target_lang && *target_lang) {
    if (!xyo::render::translate(*doc, target_lang)) {
      g_errorBuf = std::string("Unknown language: ") + target_lang;
    }
  }
  g_resultBuf = xyo::render::documentToJson(*doc);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_svg(
    const char* code,
    const char* style,
    const char* langs_csv,
    double scale,
    int inline_mode,
    int include_style) {
  g_errorBuf.clear();
  xyo::render::RenderOptions opts;
  opts.style = (style && *style) ? style : "scratch3";
  opts.languages = splitCsv(langs_csv);
  opts.scale = (scale > 0.0) ? scale : 1.0;
  opts.inlineMode = (inline_mode != 0);
  opts.includeStyle = (include_style != 0);
  auto res = xyo::render::renderCode(code ? code : "", opts, activeMeasureFn());
  g_lastWidth = res.width;
  g_lastHeight = res.height;
  g_resultBuf = std::move(res.svg);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_render_doc_json_svg(
    const char* doc_json, const char* style, double scale, int include_style) {
  g_errorBuf.clear();
  std::string err;
  auto doc = xyo::render::documentFromJson(doc_json ? doc_json : "{}", &err);
  if (!doc) {
    g_errorBuf = err;
    g_lastWidth = 0;
    g_lastHeight = 0;
    g_resultBuf.clear();
    return g_resultBuf.c_str();
  }
  xyo::render::RenderOptions opts;
  opts.style = (style && *style) ? style : "scratch3";
  opts.scale = (scale > 0.0) ? scale : 1.0;
  opts.includeStyle = (include_style != 0);
  auto res = xyo::render::renderDocument(*doc, opts, activeMeasureFn());
  g_lastWidth = res.width;
  g_lastHeight = res.height;
  g_resultBuf = std::move(res.svg);
  return g_resultBuf.c_str();
}

XYO_KEEP double xyo_render_last_width(void) { return g_lastWidth; }
XYO_KEEP double xyo_render_last_height(void) { return g_lastHeight; }
XYO_KEEP const char* xyo_render_last_error(void) { return g_errorBuf.c_str(); }

XYO_KEEP const char* xyo_render_style_css(const char* style) {
  std::string_view css = xyo::render::styleCss(style ? style : "scratch3");
  g_resultBuf.assign(css.data(), css.size());
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_astro_block_path(const char* kind, double width, double height, double head_height) {
  g_resultBuf = xyo::render::astroBlockPath(kind ? kind : "stack", width, height, head_height);
  return g_resultBuf.c_str();
}

XYO_KEEP const char* xyo_astro_translate_path(const char* path, double dx, double dy) {
  g_resultBuf = xyo::render::astroTranslatePath(path ? path : "", dx, dy);
  return g_resultBuf.c_str();
}

XYO_KEEP void* xyo_render_alloc(size_t size) { return std::malloc(size); }
XYO_KEEP void xyo_render_free(void* ptr) { std::free(ptr); }

} // extern "C"
