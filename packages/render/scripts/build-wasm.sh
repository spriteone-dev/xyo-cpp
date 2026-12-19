#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PKG_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="$PKG_DIR/dist"
mkdir -p "$OUT_DIR"

build_with_empp() {
  em++ -std=c++20 -O2 \
    -I"$PKG_DIR/include" \
    -I"$PKG_DIR/src/cpp" \
    "$PKG_DIR/src/cpp/blocks.cpp" \
    "$PKG_DIR/src/cpp/parser.cpp" \
    "$PKG_DIR/src/cpp/render_scratch3.cpp" \
    "$PKG_DIR/src/cpp/render_scratch2.cpp" \
    "$PKG_DIR/src/cpp/render_xyo.cpp" \
    "$PKG_DIR/src/cpp/c_api.cpp" \
    -sMODULARIZE=1 \
    -sEXPORT_ES6=1 \
    -sEXPORT_NAME=createXyoRenderModule \
    -sENVIRONMENT=web,webview,worker,node \
    -sALLOW_MEMORY_GROWTH=1 \
    -sALLOW_TABLE_GROWTH=1 \
    -sSTACK_SIZE=1048576 \
    -sEXPORTED_RUNTIME_METHODS='["cwrap","ccall","UTF8ToString","stringToUTF8","lengthBytesUTF8","addFunction","removeFunction"]' \
    -sEXPORTED_FUNCTIONS='["_xyo_render_set_measure_cb","_xyo_render_load_language","_xyo_render_has_language","_xyo_render_list_languages_json","_xyo_render_parse_json","_xyo_render_stringify","_xyo_render_translate","_xyo_render_translate_json","_xyo_render_doc_json_stringify","_xyo_render_doc_json_translate","_xyo_render_svg","_xyo_render_doc_json_svg","_xyo_render_last_width","_xyo_render_last_height","_xyo_render_last_error","_xyo_render_style_css","_xyo_astro_block_path","_xyo_astro_translate_path","_xyo_render_alloc","_xyo_render_free","_malloc","_free"]' \
    -o "$OUT_DIR/xyo_render.mjs"
  echo "Built WASM artifacts: $OUT_DIR/xyo_render.mjs and $OUT_DIR/xyo_render.wasm"
}

if command -v em++ >/dev/null 2>&1; then
  build_with_empp
elif command -v nix-shell >/dev/null 2>&1; then
  nix-shell -p emscripten --run "set -euo pipefail; $(declare -f build_with_empp); PKG_DIR='$PKG_DIR' OUT_DIR='$OUT_DIR' build_with_empp"
else
  echo "Error: em++ not found and nix-shell unavailable." >&2
  exit 1
fi
