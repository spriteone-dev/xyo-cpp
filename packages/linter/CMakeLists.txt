cmake_minimum_required(VERSION 3.24)
project(xyo-lint VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(XYO_LINT_BUILD_CLI "Build standalone xyo-lint CLI binary" ON)
option(XYO_LINT_BUILD_TESTS "Build xyo-lint unit test suite" ON)
option(XYO_LINT_NO_EXCEPTIONS "Build xyo-lint with -fno-exceptions -fno-rtti" ON)

if(NOT TARGET xyo::mir)
  set(XYO_MIR_BUILD_CLI OFF CACHE BOOL "" FORCE)
  set(XYO_MIR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../xyo-mir" "${CMAKE_CURRENT_BINARY_DIR}/xyo-mir")
endif()

add_library(xyo_lint STATIC
  src/ast.cpp
  src/linter.cpp
  src/bugs_1.cpp
  src/bugs_2.cpp
  src/bugs_3.cpp
  src/bugs_4.cpp
  src/smells_1.cpp
  src/smells_2.cpp
  src/smells_3.cpp
  src/smells_4.cpp
  src/perfumes_1.cpp
  src/perfumes_2.cpp
  src/metrics_1.cpp
  src/metrics_2.cpp
  src/metrics_3.cpp
)
add_library(xyo::lint ALIAS xyo_lint)

target_include_directories(xyo_lint PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(xyo_lint PUBLIC xyo::mir)

if(XYO_LINT_NO_EXCEPTIONS)
  if(MSVC)
    target_compile_options(xyo_lint PRIVATE /EHs-c- /GR-)
  else()
    target_compile_options(xyo_lint PRIVATE -fno-exceptions -fno-rtti)
  endif()
endif()

if(XYO_LINT_BUILD_CLI)
  add_executable(xyo-lint tools/xyo-lint/main.cpp)
  target_link_libraries(xyo-lint PRIVATE xyo::lint)
  if(XYO_LINT_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo-lint PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo-lint PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
endif()

if(XYO_LINT_BUILD_TESTS)
  enable_testing()
  add_executable(xyo-lint-tests tests/test_linter.cpp)
  target_link_libraries(xyo-lint-tests PRIVATE xyo::lint)
  if(XYO_LINT_NO_EXCEPTIONS)
    if(MSVC)
      target_compile_options(xyo-lint-tests PRIVATE /EHs-c- /GR-)
    else()
      target_compile_options(xyo-lint-tests PRIVATE -fno-exceptions -fno-rtti)
    endif()
  endif()
  add_test(NAME xyo-lint-unit COMMAND xyo-lint-tests)
endif()
