#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Optional JS/host text measurement callback:
// Returns pixel width for UTF-8 `text` in `font` (CSS font string).
typedef double (*xyo_measure_text_fn)(
    const char* text,
    size_t text_len,
    const char* font,
    size_t font_len,
    int is_scratch2);

void xyo_render_set_measure_cb(xyo_measure_text_fn cb);

// Load a scratchblocks locale JSON for language `code` (e.g. "ja", "de").
// Returns 1 on success, 0 on failure (inspect xyo_render_last_error()).
int xyo_render_load_language(const char* code, const char* json);
int xyo_render_has_language(const char* code);
const char* xyo_render_list_languages_json(void);

// Parse scratchblocks text into Document JSON.
// `langs_csv` is comma-separated language codes, e.g. "en,ja".
const char* xyo_render_parse_json(const char* code, const char* langs_csv, int inline_mode);

// Parse and stringify back to canonical scratchblocks syntax.
const char* xyo_render_stringify(const char* code, const char* langs_csv, int inline_mode);

// Parse, translate to `target_lang`, and return stringified scratchblocks syntax.
const char* xyo_render_translate(const char* code, const char* langs_csv, const char* target_lang, int inline_mode);

// Parse, translate to `target_lang`, and return Document JSON.
const char* xyo_render_translate_json(const char* code, const char* langs_csv, const char* target_lang, int inline_mode);

// Stringify a Document JSON back to scratchblocks text.
const char* xyo_render_doc_json_stringify(const char* doc_json);

// Translate a Document JSON to `target_lang` and return updated Document JSON.
const char* xyo_render_doc_json_translate(const char* doc_json, const char* target_lang);

// Render scratchblocks text directly to SVG string.
// `style` is "scratch3", "scratch3-high-contrast", "scratch2", or "xyo".
// Sets last rendered width/height retrievable via xyo_render_last_width/height().
const char* xyo_render_svg(
    const char* code,
    const char* style,
    const char* langs_csv,
    double scale,
    int inline_mode,
    int include_style);

// Render a Document JSON directly to SVG string.
const char* xyo_render_doc_json_svg(
    const char* doc_json,
    const char* style,
    double scale,
    int include_style);

double xyo_render_last_width(void);
double xyo_render_last_height(void);
const char* xyo_render_last_error(void);
const char* xyo_render_style_css(const char* style);

// Astro scratchGeometry.ts compatible functions
const char* xyo_astro_block_path(const char* kind, double width, double height, double head_height);
const char* xyo_astro_translate_path(const char* path, double dx, double dy);

// Memory helpers for WASM callers
void* xyo_render_alloc(size_t size);
void xyo_render_free(void* ptr);

#ifdef __cplusplus
}
#endif
