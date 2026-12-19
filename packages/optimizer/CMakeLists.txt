cmake_minimum_required(VERSION 3.24)
project(xyo-optimizer VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(XYO_OPTIMIZER_BUILD_CLI "Build standalone xyo-optimizer CLI binary" ON)
option(XYO_OPTIMIZER_BUILD_TESTS "Build xyo-optimizer unit test suite" ON)
option(XYO_OPTIMIZER_NO_EXCEPTIONS "Build xyo-optimizer with -fno-exceptions -fno-rtti" ON)
option(XYO_OPTIMIZER_BUILD_NAPI "Build Node-API native addon (.node)" OFF)
option(XYO_OPTIMIZER_BUILD_WASM "Build Emscripten WASM module (.mjs + .wasm)" OFF)

if(XYO_OPTIMIZER_BUILD_NAPI)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

if(NOT TARGET xyo::mir)
  set(XYO_MIR_BUILD_CLI OFF CACHE BOOL "" FORCE)
  set(XYO_MIR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../xyo-mir" "${CMAKE_CURRENT_BINARY_DIR}/xyo-mir")
endif()

add_library(xyo_optimizer STATIC src/sb3_minify.cpp src/sb3_rewrite.cpp)
add_library(xyo::optimizer ALIAS xyo_optimizer)

target_include_directories(xyo_optimizer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(xyo_optimizer PUBLIC xyo::mir)

if(XYO_OPTIMIZER_NO_EXCEPTIONS)
  if(MSVC)
    target_compile_options(xyo_optimizer PRIVATE /EHs-c- /GR-)
  else()
    target_compile_options(xyo_optimizer PRIVATE -fno-exceptions -fno-rtti)
  endif()
endif()

if(XYO_OPTIMIZER_BUILD_CLI)
  add_executable(xyo-optimizer tools/xyo-optimizer/main.cpp)
  target_link_libraries(xyo-optimizer PRIVATE xyo::optimizer)
  if(XYO_OPTIMIZER_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo-optimizer PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo-optimizer PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
endif()

if(XYO_OPTIMIZER_BUILD_TESTS)
  enable_testing()
  add_executable(xyo-optimizer-tests tests/test_optimizer.cpp)
  target_link_libraries(xyo-optimizer-tests PRIVATE xyo::optimizer)
  if(XYO_OPTIMIZER_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo-optimizer-tests PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo-optimizer-tests PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
  add_test(NAME xyo-optimizer-unit COMMAND xyo-optimizer-tests)
endif()

if(XYO_OPTIMIZER_BUILD_NAPI)
  set(XYO_NODE_API_INCLUDE_DIR "" CACHE PATH "Path to directory containing node_api.h")
  if(NOT XYO_NODE_API_INCLUDE_DIR)
    find_path(XYO_NODE_API_INCLUDE_DIR node_api.h
      HINTS /usr/include/node /usr/local/include/node /opt/homebrew/include/node)
  endif()
  if(NOT XYO_NODE_API_INCLUDE_DIR)
    message(FATAL_ERROR "node_api.h not found. Set -DXYO_NODE_API_INCLUDE_DIR=<path>")
  endif()

  add_library(xyo_optimizer_napi MODULE bindings/napi/xyo_optimizer_napi.cpp)
  target_include_directories(xyo_optimizer_napi PRIVATE "${XYO_NODE_API_INCLUDE_DIR}")
  target_link_libraries(xyo_optimizer_napi PRIVATE xyo::optimizer)
  set_target_properties(xyo_optimizer_napi PROPERTIES
    PREFIX ""
    OUTPUT_NAME "xyo_optimizer"
    SUFFIX ".node")
  if(XYO_OPTIMIZER_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo_optimizer_napi PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo_optimizer_napi PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
  if(APPLE)
    target_link_options(xyo_optimizer_napi PRIVATE -undefined dynamic_lookup)
  elseif(WIN32)
    set(XYO_NODE_API_LIB "" CACHE FILEPATH "Path to node.lib for Windows N-API builds")
    if(XYO_NODE_API_LIB)
      target_link_libraries(xyo_optimizer_napi PRIVATE "${XYO_NODE_API_LIB}")
    endif()
  endif()
endif()

if(XYO_OPTIMIZER_BUILD_WASM)
  if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "XYO_OPTIMIZER_BUILD_WASM requires Emscripten (emcmake cmake ...)")
  endif()
  add_executable(xyo_optimizer_wasm bindings/wasm/xyo_optimizer_wasm.cpp)
  target_link_libraries(xyo_optimizer_wasm PRIVATE xyo::optimizer)
  set_target_properties(xyo_optimizer_wasm PROPERTIES
    OUTPUT_NAME "xyo_optimizer_wasm"
    SUFFIX ".mjs")
  if(XYO_OPTIMIZER_NO_EXCEPTIONS)
    target_compile_options(xyo_optimizer_wasm PRIVATE -fno-exceptions -fno-rtti)
  endif()
  target_link_options(xyo_optimizer_wasm PRIVATE
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createXyoOptimizerWasm
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=2097152
    -sENVIRONMENT=web,worker,node
    "-sEXPORTED_RUNTIME_METHODS=HEAPU8")
endif()
