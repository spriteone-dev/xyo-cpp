cmake_minimum_required(VERSION 3.24)
project(xyo-plus VERSION 1.3.7 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(XYO_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../xyo-cpp")
if(NOT EXISTS "${XYO_CPP_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "xyo-cpp package not found at ${XYO_CPP_DIR}")
endif()

# Standalone mode: build the xyo core library from the sibling package.
# When included via add_subdirectory() from xyo-cpp, the `xyo` target
# already exists and this block is skipped.
if(NOT TARGET xyo)
  set(XYO_BUILD_SHELL OFF CACHE BOOL "Build xyo CLI shell" FORCE)
  add_subdirectory("${XYO_CPP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/xyo-cpp")
endif()

# Integrate xyo-lint (packages/linter) into xyo so `xyo lint` is available.
if(NOT TARGET xyo::lint)
  set(XYO_LINT_BUILD_CLI OFF CACHE BOOL "Build standalone xyo-lint CLI binary" FORCE)
  set(XYO_LINT_BUILD_TESTS OFF CACHE BOOL "Build xyo-lint unit test suite" FORCE)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../linter" "${CMAKE_CURRENT_BINARY_DIR}/xyo-lint")
endif()
target_link_libraries(xyo PUBLIC xyo::lint)

option(XYO_QT "Enable the Qt Quick launcher when a dynamically-linked Qt6 is found" ON)
option(XYO_LINK_JEMALLOC "Link xyo CLI with jemalloc for faster SB3 startup (Linux)" OFF)
if(XYO_LINK_JEMALLOC)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR EMSCRIPTEN OR XYO_STATIC)
    message(FATAL_ERROR "XYO_LINK_JEMALLOC requires a dynamic native Linux CLI build")
  endif()
  if(NOT XYO_JEMALLOC_LIBRARY)
    find_library(XYO_JEMALLOC_LIBRARY NAMES jemalloc REQUIRED)
  endif()
  message(STATUS "Using native jemalloc allocator: ${XYO_JEMALLOC_LIBRARY}")
endif()

# Paths/resources that live in the xyo-cpp package. When included from
# xyo-cpp these are already set in the parent directory scope; in
# standalone mode they are not inherited from the child subdirectory,
# so recompute them here.
if(NOT XYO_EMBED_SCRIPT)
  set(XYO_EMBED_SCRIPT "${XYO_CPP_DIR}/cmake/embed_binary.cmake")
endif()
if(NOT XYO_FONT_REGULAR)
  set(XYO_FONT_REGULAR "${XYO_CPP_DIR}/third_party/fonts/LiberationSans-Regular.ttf")
endif()
if(NOT XYO_FONT_BOLD)
  set(XYO_FONT_BOLD "${XYO_CPP_DIR}/third_party/fonts/LiberationSans-Bold.ttf")
endif()
if(NOT XYO_FONT_INC_DIR)
  set(XYO_FONT_INC_DIR "${CMAKE_CURRENT_BINARY_DIR}/xyo-cpp/font_data")
endif()

# --- シェル ---
# Qt Quick ランチャー: Qt6 が見つかれば gui_qt.cpp（QML UI）を使う。
# 無ければ `xyo gui` は「Qt6 未導入」のスタブを返す。
# Qt は LGPL なので動的リンク（.dll/.so/.dylib）必須: XYO_STATIC の
# 完全静的ビルドでは探さず、共有ライブラリの Qt だけを使う。
set(XYO_QT_GUI OFF)
if(XYO_QT AND NOT EMSCRIPTEN AND NOT XYO_STATIC)
  find_package(Qt6 QUIET COMPONENTS Quick Qml Gui)
  if(Qt6_FOUND)
    get_target_property(_xyo_qt_type Qt6::Core TYPE)
    if(_xyo_qt_type STREQUAL "SHARED_LIBRARY")
      set(XYO_QT_GUI ON)
      message(STATUS "Qt6 Quick found (${Qt6_VERSION}): Qt Quick launcher enabled")
    else()
      message(STATUS "Qt6 found but ${_xyo_qt_type} (LGPL requires dynamic linking): 'xyo gui' launcher disabled")
    endif()
  else()
    message(STATUS "Qt6 Quick not found: 'xyo gui' launcher disabled")
  endif()
elseif(XYO_STATIC)
  message(STATUS "XYO_STATIC: Qt Quick launcher disabled (LGPL requires dynamic linking)")
endif()
add_executable(xyo-cli src/main.cpp src/gui_qt.cpp src/launcher_core.cpp
               src/build_info.cpp src/launcher.qrc src/wasm_command.cpp)
target_link_libraries(xyo-cli PRIVATE xyo)
if(TARGET xyo::optimizer)
  target_link_libraries(xyo-cli PRIVATE xyo::optimizer)
endif()
if(NOT MSVC)
  target_compile_options(xyo-cli PRIVATE -fno-exceptions -fno-rtti)
endif()
if(XYO_QT_GUI)
  # gui_qt.cpp 内の Q_OBJECT クラスと qml/Launcher.qml リソース用。
  set_target_properties(xyo-cli PROPERTIES AUTOMOC ON AUTORCC ON)
  target_compile_definitions(xyo-cli PRIVATE XYO_HAVE_QT=1)
  target_link_libraries(xyo-cli PRIVATE Qt6::Quick Qt6::Qml Qt6::Gui)
endif()
if(XYO_LINK_JEMALLOC)
  # Keep the allocator in DT_NEEDED even when the executable has no direct
  # unresolved malloc symbol (the core library may hide libc references).
  # Flag ordering is significant: restore as-needed immediately afterward.
  target_link_libraries(xyo-cli PRIVATE
    "-Wl,--push-state,--no-as-needed"
    "${XYO_JEMALLOC_LIBRARY}"
    "-Wl,--pop-state")
endif()
# Native batched UI: no external UI framework, reuse SDL2 and stb.
# In standalone mode SDL2_FOUND set inside the xyo-cpp subdirectory does
# not propagate here, so also accept the SDL2 targets xyo links PUBLIC.
set(_xyo_plus_have_sdl2 OFF)
if(SDL2_FOUND)
  set(_xyo_plus_have_sdl2 ON)
endif()
if(TARGET SDL2::SDL2 OR TARGET SDL2::SDL2-static OR TARGET PkgConfig::SDL2)
  set(_xyo_plus_have_sdl2 ON)
endif()
if(_xyo_plus_have_sdl2 AND NOT EMSCRIPTEN)
  target_sources(xyo-cli PRIVATE "${XYO_CPP_DIR}/src/ui/draw.cpp"
                                 "${XYO_CPP_DIR}/src/ui/font.cpp")
  if(EXISTS "${XYO_FONT_REGULAR}" AND EXISTS "${XYO_FONT_BOLD}")
    target_sources(xyo-cli PRIVATE ${XYO_FONT_INC_DIR}/xyo_fonts.inc)
    target_include_directories(xyo-cli PRIVATE ${XYO_FONT_INC_DIR})
    target_compile_definitions(xyo-cli PRIVATE XYO_HAVE_EMBEDDED_FONT=1)
    add_dependencies(xyo-cli xyo)   # xyo_fonts.inc は xyo ビルドが生成
  endif()
  # --- デフォルトプロジェクト（File→New。scratch-gui の default-project と同一）---
  if(EXISTS "${XYO_CPP_DIR}/assets/default.sb3")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/font_data")
    set(XYO_DEFPROJ_INC "${CMAKE_CURRENT_BINARY_DIR}/font_data/xyo_default_project.inc")
    add_custom_command(
      OUTPUT ${XYO_DEFPROJ_INC}
      COMMAND ${CMAKE_COMMAND}
              "-DXYO_EMBED_OUT=${XYO_DEFPROJ_INC}"
              "-DXYO_EMBED_ARGS=xyoDefaultProject;${XYO_CPP_DIR}/assets/default.sb3"
              -P ${XYO_EMBED_SCRIPT}
      DEPENDS "${XYO_CPP_DIR}/assets/default.sb3" ${XYO_EMBED_SCRIPT}
      VERBATIM)
    target_sources(xyo-cli PRIVATE ${XYO_DEFPROJ_INC})
    target_include_directories(xyo-cli PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/font_data")
    target_compile_definitions(xyo-cli PRIVATE XYO_HAVE_DEFAULT_PROJECT=1)
  endif()
endif()
set_target_properties(xyo-cli PROPERTIES OUTPUT_NAME xyo)
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # Included from xyo-cpp: keep `xyo` at the top build-dir root, where CI
  # and release packaging expect it.
  set_target_properties(xyo-cli PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
if(EMSCRIPTEN)
  # WASM は 32bit 直線メモリ。大規模プロジェクト用にヒープ成長 +
  # 深い再帰/JSON パース用にスタックを増量する。
  target_link_options(xyo-cli PRIVATE
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=5242880)
  # XYO_WASM_ASYNCIFY: sleep/poll をサスペンド点にする（ブラウザの
  #   'xyo play' メインループ用）。Node 実行でも有効化して検証できる。
  # XYO_WASM_BROWSER: HTML シェル + MEMFS のブラウザ出力にする
  #   （OFF = Node の headless CLI: NODERAWFS + EXIT_RUNTIME）。
  option(XYO_WASM_ASYNCIFY "Emscripten: enable Asyncify (browser play)" OFF)
  option(XYO_WASM_BROWSER "Emscripten: emit the browser HTML shell (play)" OFF)
  option(XYO_WASM_ASSERTIONS "Emscripten: enable runtime assertions in browser shell" OFF)
  # wasm SIMD128 is used by the host runtime's vectorized list scan and
  # by generated modules' direct list scan. Disable for old engines.
  option(XYO_WASM_SIMD128 "Emscripten: enable wasm SIMD128 runtime kernels" ON)
  if(XYO_WASM_SIMD128)
    target_compile_options(xyo PRIVATE -msimd128)
  endif()
  # XYO_WASM_JIT: 実行時 wasm 生成 JIT（Phase C）のブリッジを有効化する。
  #   -sIMPORTED_MEMORY で JS 提供の WebAssembly.Memory を共有し、
  #   -sMODULARIZE で createXyo(options) 形式にし、生成モジュールへ
  #   memory とヘルパ（_xyo_wasm_h）を渡せるようにする。
  option(XYO_WASM_JIT "Emscripten: enable the runtime wasm-module JIT bridge" OFF)
  if(XYO_JIT AND (XYO_JIT_BACKEND STREQUAL "wasm" OR
                  XYO_JIT_BACKEND STREQUAL "native"))
    # wasm backend は専用 AST lowering、native backend は xyo dialect
    # lowering を使うが、実行時に必要な動的 module bridge は共通。
    set(XYO_WASM_JIT ON CACHE BOOL "Enable browser WASM module bridge" FORCE)
    target_compile_definitions(xyo PRIVATE XYO_WASM_HOTSPOT=1)
  endif()
  if(XYO_WASM_JIT)
    target_link_options(xyo-cli PRIVATE
      -sIMPORTED_MEMORY=1
      -sMODULARIZE=1
      -sEXPORT_NAME=createXyo
      -sMAXIMUM_MEMORY=2147483648
      -sALLOW_TABLE_GROWTH=1
      -sEXPORTED_FUNCTIONS=_main,_xyo_wasm_h,_xyo_wasm_now,_xyo_wasm_mod,_xyo_wasm_mathop,_xyo_wasm_math_table,_xyo_wasm_letter_eq,_xyo_wasm_ascii_cache,_xyo_wasm_selftest,_xyo_full_aot_g,_xyo_webgpu_warmup,_xyo_wasm_register_numeric_table,_xyo_wasm_register_hot_table,_xyo_compile_html)
  endif()
  if(XYO_WASM_ASYNCIFY)
    target_link_options(xyo-cli PRIVATE -sASYNCIFY)
  endif()
  if(XYO_WASM_ASSERTIONS)
    target_link_options(xyo-cli PRIVATE -sASSERTIONS=1)
  endif()
  if(XYO_WASM_BROWSER)
    if(XYO_WASM_ASYNCIFY)
      target_compile_definitions(xyo-cli PRIVATE XYO_WASM_BROWSER=1)
    endif()
    target_link_options(xyo-cli PRIVATE
      -sENVIRONMENT=web
      -sFORCE_FILESYSTEM=1
      -sINVOKE_RUN=0
      -sEXPORTED_RUNTIME_METHODS=callMain,FS,ENV
      --shell-file "${XYO_CPP_DIR}/web/shell.html")
    set_target_properties(xyo-cli PROPERTIES SUFFIX ".html")
    # シェル変更で再リンクされるように依存を明示（emcc は追跡しない）
    set_property(TARGET xyo-cli APPEND PROPERTY
      LINK_DEPENDS "${XYO_CPP_DIR}/web/shell.html")
  else()
    # headless CLI（Node）: NODERAWFS で実ファイルを読み、main 復帰で終了。
    target_link_options(xyo-cli PRIVATE
      -sEXIT_RUNTIME=1
      -sNODERAWFS=1
      -sENVIRONMENT=node)
  endif()
endif()

# Local end-to-end WASM HotSpot validation: available with tests=OFF.
# The real Emscripten output is run under Node, using the interpreter as oracle.
if(EMSCRIPTEN AND XYO_JIT AND XYO_JIT_BACKEND STREQUAL "wasm" AND
   TARGET xyo-cli AND NOT XYO_WASM_BROWSER)
  find_package(Python3 QUIET COMPONENTS Interpreter)
  find_program(XYO_WASM_HOT_NODE node)
  if(Python3_Interpreter_FOUND AND XYO_WASM_HOT_NODE)
    add_custom_target(check-wasm-hotspot
      COMMAND "${Python3_EXECUTABLE}"
              "${XYO_CPP_DIR}/tests/differential/wasm_hotspot_integration.py"
              "$<TARGET_FILE:xyo-cli>" --out "${CMAKE_BINARY_DIR}"
              --node "${XYO_WASM_HOT_NODE}"
      COMMAND "${Python3_EXECUTABLE}"
              "${XYO_CPP_DIR}/tests/differential/wasm_compat_fuzz.py"
              "$<TARGET_FILE:xyo-cli>" --out "${CMAKE_BINARY_DIR}"
              --cases 32
      DEPENDS xyo-cli
      USES_TERMINAL
      VERBATIM)
    # Cross-backend LLVM<->WASM compatibility sweep. Needs a native LLVM
    # build of the same source tree to compare against:
    #   cmake -DXYO_NATIVE_LLVM_XYO=/path/to/native/xyo ...
    #   cmake --build <build> --target check-wasm-compat
    # The Binaryen addon is optional; without it Binaryen-only suites SKIP.
    set(XYO_NATIVE_LLVM_XYO "" CACHE FILEPATH
        "Native LLVM xyo binary used by check-wasm-compat")
    add_custom_target(check-wasm-compat
      COMMAND "${Python3_EXECUTABLE}"
              "${XYO_CPP_DIR}/tests/differential/llvm_wasm_compat_sweep.py"
              "$<TARGET_FILE:xyo-cli>"
              --llvm "${XYO_NATIVE_LLVM_XYO}"
              --addon "${CMAKE_BINARY_DIR}/binaryen-host.node"
              --out "${CMAKE_BINARY_DIR}/compat-sweep"
      DEPENDS xyo-cli
      USES_TERMINAL
      VERBATIM)
  endif()
endif()
