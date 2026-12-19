cmake_minimum_required(VERSION 3.16)
project(xyo_render LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(XYO_RENDER_SOURCES
  src/cpp/blocks.cpp
  src/cpp/parser.cpp
  src/cpp/render_scratch3.cpp
  src/cpp/render_scratch2.cpp
  src/cpp/render_xyo.cpp
  src/cpp/c_api.cpp
)

add_library(xyo_render STATIC ${XYO_RENDER_SOURCES})
target_include_directories(xyo_render
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp
)

if(EMSCRIPTEN)
  add_executable(xyo_render_wasm src/cpp/c_api.cpp)
  target_link_libraries(xyo_render_wasm PRIVATE xyo_render)
  set_target_properties(xyo_render_wasm PROPERTIES
    OUTPUT_NAME "xyo_render"
    SUFFIX ".mjs"
  )
  target_link_options(xyo_render_wasm PRIVATE
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createXyoRenderModule
    -sENVIRONMENT=web,webview,worker,node
    -sALLOW_MEMORY_GROWTH=1
    -sALLOW_TABLE_GROWTH=1
    -sSTACK_SIZE=1048576
    -sEXPORTED_RUNTIME_METHODS=["cwrap","ccall","UTF8ToString","stringToUTF8","lengthBytesUTF8","addFunction","removeFunction"]
    -sEXPORTED_FUNCTIONS=["_xyo_render_set_measure_cb","_xyo_render_load_language","_xyo_render_has_language","_xyo_render_list_languages_json","_xyo_render_parse_json","_xyo_render_stringify","_xyo_render_translate","_xyo_render_translate_json","_xyo_render_doc_json_stringify","_xyo_render_doc_json_translate","_xyo_render_svg","_xyo_render_doc_json_svg","_xyo_render_last_width","_xyo_render_last_height","_xyo_render_last_error","_xyo_render_style_css","_xyo_astro_block_path","_xyo_astro_translate_path","_xyo_render_alloc","_xyo_render_free","_malloc","_free"]
  )
else()
  add_executable(xyo-render src/cpp/cli.cpp)
  target_link_libraries(xyo-render PRIVATE xyo_render)

  enable_testing()
  add_executable(test_xyo_render tests/cpp/test_render.cpp)
  target_link_libraries(test_xyo_render PRIVATE xyo_render)
  target_include_directories(test_xyo_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp)
  target_compile_definitions(test_xyo_render PRIVATE XYO_RENDER_LOCALES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/locales")
  add_test(NAME xyo_render_unit COMMAND test_xyo_render)
endif()
