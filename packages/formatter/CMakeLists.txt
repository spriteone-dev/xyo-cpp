cmake_minimum_required(VERSION 3.24)
project(xyo-fmt VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(XYO_FMT_BUILD_CLI "Build standalone xyo-fmt CLI binary" ON)
option(XYO_FMT_BUILD_TESTS "Build xyo-fmt unit test suite" ON)
option(XYO_FMT_NO_EXCEPTIONS "Build xyo-fmt with -fno-exceptions -fno-rtti" ON)
option(XYO_FMT_BUILD_NAPI "Build Node-API native addon (.node)" OFF)
option(XYO_FMT_BUILD_WASM "Build Emscripten WASM module (.mjs + .wasm)" OFF)

if(XYO_FMT_BUILD_NAPI)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

if(NOT TARGET xyo::mir)
  set(XYO_MIR_BUILD_CLI OFF CACHE BOOL "" FORCE)
  set(XYO_MIR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../xyo-mir" "${CMAKE_CURRENT_BINARY_DIR}/xyo-mir")
endif()

add_library(xyo_fmt STATIC src/sb3_format.cpp)
add_library(xyo::fmt ALIAS xyo_fmt)

target_include_directories(xyo_fmt PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(xyo_fmt PUBLIC xyo::mir)

if(XYO_FMT_NO_EXCEPTIONS)
  if(MSVC)
    target_compile_options(xyo_fmt PRIVATE /EHs-c- /GR-)
  else()
    target_compile_options(xyo_fmt PRIVATE -fno-exceptions -fno-rtti)
  endif()
endif()

if(XYO_FMT_BUILD_CLI)
  add_executable(xyo-fmt tools/xyo-fmt/main.cpp)
  target_link_libraries(xyo-fmt PRIVATE xyo::fmt)
  if(XYO_FMT_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo-fmt PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo-fmt PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
endif()

if(XYO_FMT_BUILD_TESTS)
  enable_testing()
  add_executable(xyo-fmt-tests tests/test_formatter.cpp)
  target_link_libraries(xyo-fmt-tests PRIVATE xyo::fmt)
  if(XYO_FMT_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo-fmt-tests PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo-fmt-tests PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
  add_test(NAME xyo-fmt-unit COMMAND xyo-fmt-tests)
endif()

if(XYO_FMT_BUILD_NAPI)
  set(XYO_NODE_API_INCLUDE_DIR "" CACHE PATH "Path to directory containing node_api.h")
  if(NOT XYO_NODE_API_INCLUDE_DIR)
    find_path(XYO_NODE_API_INCLUDE_DIR node_api.h
      HINTS /usr/include/node /usr/local/include/node /opt/homebrew/include/node)
  endif()
  if(NOT XYO_NODE_API_INCLUDE_DIR)
    message(FATAL_ERROR "node_api.h not found. Set -DXYO_NODE_API_INCLUDE_DIR=<path>")
  endif()

  add_library(xyo_fmt_napi MODULE bindings/napi/xyo_fmt_napi.cpp)
  target_include_directories(xyo_fmt_napi PRIVATE "${XYO_NODE_API_INCLUDE_DIR}")
  target_link_libraries(xyo_fmt_napi PRIVATE xyo::fmt)
  set_target_properties(xyo_fmt_napi PROPERTIES
    PREFIX ""
    OUTPUT_NAME "xyo_fmt"
    SUFFIX ".node")
  if(XYO_FMT_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo_fmt_napi PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo_fmt_napi PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
  if(APPLE)
    target_link_options(xyo_fmt_napi PRIVATE -undefined dynamic_lookup)
  elseif(WIN32)
    set(XYO_NODE_API_LIB "" CACHE FILEPATH "Path to node.lib for Windows N-API builds")
    if(XYO_NODE_API_LIB)
      target_link_libraries(xyo_fmt_napi PRIVATE "${XYO_NODE_API_LIB}")
    endif()
  endif()
endif()

if(XYO_FMT_BUILD_WASM)
  if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "XYO_FMT_BUILD_WASM requires Emscripten (emcmake cmake ...)")
  endif()
  add_executable(xyo_fmt_wasm bindings/wasm/xyo_fmt_wasm.cpp)
  target_link_libraries(xyo_fmt_wasm PRIVATE xyo::fmt)
  set_target_properties(xyo_fmt_wasm PROPERTIES
    OUTPUT_NAME "xyo_fmt_wasm"
    SUFFIX ".mjs")
  if(XYO_FMT_NO_EXCEPTIONS)
    target_compile_options(xyo_fmt_wasm PRIVATE -fno-exceptions -fno-rtti)
  endif()
  target_link_options(xyo_fmt_wasm PRIVATE
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createXyoFmtWasm
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=2097152
    -sENVIRONMENT=web,worker,node
    "-sEXPORTED_RUNTIME_METHODS=HEAPU8")
endif()
