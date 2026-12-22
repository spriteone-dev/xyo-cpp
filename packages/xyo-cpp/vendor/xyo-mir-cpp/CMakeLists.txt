cmake_minimum_required(VERSION 3.24)
project(xyo-mir VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(XYO_MIR_BUILD_CLI "Build standalone xyo-mir CLI binary" ON)
option(XYO_MIR_BUILD_WASM "Build standalone Emscripten WASM module (xyo_mir_wasm)" OFF)
option(XYO_MIR_BUILD_TESTS "Build xyo-mir unit test suite" ON)
option(XYO_MIR_NO_EXCEPTIONS "Build xyo-mir with -fno-exceptions -fno-rtti" ON)
option(XYO_MIR_JSON_YYJSON "Use system yyjson for JSON parsing" OFF)
option(XYO_MIR_ZLIB_STATIC "Link zlib from a static archive" OFF)

set(XYO_MIR_SOURCES
  src/json.cpp
  src/zip.cpp
  src/cast.cpp
  src/sb3_parser.cpp
  src/sb2_parser.cpp
  src/host_ops.cpp
  src/mir.cpp
  src/verifier.cpp
  src/printer.cpp
  src/lower_sb3.cpp
  src/deps.cpp
  src/flow_graph.cpp
  src/opt/opt.cpp
  src/opt/proc_summary.cpp
  src/opt/type_flow.cpp
  src/opt/int_range.cpp
  src/opt/specialize.cpp
  src/opt/const_fold.cpp
  src/opt/cse.cpp
  src/opt/dce.cpp
  src/opt/loop_promote.cpp
  src/opt/const_loop.cpp
  src/opt/if_hoist.cpp
  src/opt/list_vec.cpp
  src/dialect/dialect_ir.cpp
  src/dialect/dialect_passes.cpp
)

add_library(xyo_mir STATIC ${XYO_MIR_SOURCES})
add_library(xyo::mir ALIAS xyo_mir)

target_include_directories(xyo_mir PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(XYO_MIR_NO_EXCEPTIONS)
  if(MSVC)
    target_compile_options(xyo_mir PRIVATE /EHs-c- /GR-)
  else()
    target_compile_options(xyo_mir PRIVATE -fno-exceptions -fno-rtti)
  endif()
endif()

if(EMSCRIPTEN)
  target_compile_options(xyo_mir PUBLIC -sUSE_ZLIB=1)
  target_link_options(xyo_mir PUBLIC -sUSE_ZLIB=1)
else()
  find_package(ZLIB REQUIRED)
  if(XYO_MIR_ZLIB_STATIC)
    find_library(XYO_MIR_ZLIB_STATIC_LIBRARY NAMES libz.a z REQUIRED)
    target_link_libraries(xyo_mir PUBLIC "${XYO_MIR_ZLIB_STATIC_LIBRARY}")
    if(ZLIB_INCLUDE_DIRS)
      target_include_directories(xyo_mir PUBLIC ${ZLIB_INCLUDE_DIRS})
    endif()
  else()
    target_link_libraries(xyo_mir PUBLIC ZLIB::ZLIB)
  endif()
endif()

if(XYO_MIR_JSON_YYJSON)
  find_path(XYO_MIR_YYJSON_INCLUDE_DIR NAMES yyjson.h REQUIRED)
  find_library(XYO_MIR_YYJSON_LIBRARY NAMES yyjson REQUIRED)
  target_include_directories(xyo_mir PRIVATE "${XYO_MIR_YYJSON_INCLUDE_DIR}")
  target_compile_definitions(xyo_mir PRIVATE XYO_HAVE_YYJSON=1)
  target_link_libraries(xyo_mir PUBLIC "${XYO_MIR_YYJSON_LIBRARY}")
endif()

if(XYO_MIR_BUILD_CLI)
  add_executable(xyo-mir tools/xyo-mir/main.cpp)
  target_link_libraries(xyo-mir PRIVATE xyo::mir)
  if(XYO_MIR_NO_EXCEPTIONS AND NOT MSVC)
    target_compile_options(xyo-mir PRIVATE -fno-exceptions -fno-rtti)
  endif()
endif()

if(EMSCRIPTEN AND XYO_MIR_BUILD_WASM)
  add_executable(xyo_mir_wasm tools/xyo-mir-wasm/bridge.cpp)
  target_link_libraries(xyo_mir_wasm PRIVATE xyo::mir)
  if(XYO_MIR_NO_EXCEPTIONS)
    target_compile_options(xyo_mir_wasm PRIVATE -fno-exceptions -fno-rtti)
  endif()
  set_target_properties(xyo_mir_wasm PROPERTIES SUFFIX ".mjs")
  target_link_options(xyo_mir_wasm PRIVATE
    --no-entry
    -sSTACK_SIZE=5242880
    -sALLOW_MEMORY_GROWTH=1
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createXyoMir
    -sENVIRONMENT=web,worker,node
    "-sEXPORTED_FUNCTIONS=['_malloc','_free','_xyo_mir_optimize_sb3_json','_xyo_mir_optimize_sb3_text','_xyo_mir_last_error']"
    "-sEXPORTED_RUNTIME_METHODS=['HEAPU8','UTF8ToString']"
  )
endif()

if(XYO_MIR_BUILD_TESTS)
  enable_testing()
  add_executable(xyo-mir-tests tests/test_xyo_mir.cpp)
  target_link_libraries(xyo-mir-tests PRIVATE xyo::mir)
  if(XYO_MIR_NO_EXCEPTIONS AND NOT MSVC)
    target_compile_options(xyo-mir-tests PRIVATE -fno-exceptions -fno-rtti)
  endif()
  add_test(NAME xyo-mir-unit COMMAND xyo-mir-tests)
endif()
