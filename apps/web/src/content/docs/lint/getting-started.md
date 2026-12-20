---
title: Getting Started
description: Build the standalone xyo-lint C++20 CLI and library, and run your first checks and metrics.
---

`xyo-lint` is a standalone C++20 package in `packages/linter`. You need CMake 3.24+, a C++20 compiler (GCC, Clang, or MSVC), and optionally Ninja. It has no runtime dependencies outside `packages/xyo-mir`; a standalone build adds `../xyo-mir` automatically.

## Build

From the root of the repository:

```sh
cmake -S packages/linter -B packages/linter/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build packages/linter/build -j
ctest --test-dir packages/linter/build --output-on-failure
```

Outputs for the default build directory:

- `packages/linter/build/xyo-lint` — CLI executable
- `packages/linter/build/xyo-lint-tests` — unit test executable
- `packages/linter/build/libxyo_lint.a` (or platform equivalent) — static library

The standalone build sets `XYO_MIR_BUILD_CLI=OFF` and `XYO_MIR_BUILD_TESTS=OFF` for its internal `xyo-mir` sub-build.

### Build options

| Option | Default | Effect |
| --- | --- | --- |
| `XYO_LINT_BUILD_CLI` | `ON` | Build the `xyo-lint` command-line executable. |
| `XYO_LINT_BUILD_TESTS` | `ON` | Build `xyo-lint-tests` and register the `xyo-lint-unit` CTest. |
| `XYO_LINT_NO_EXCEPTIONS` | `ON` | Compile with `-fno-exceptions -fno-rtti` (`/EHs-c- /GR-` on MSVC). |

## Quickstart

Run all finders on a `.sb3` project (console output):

```sh
./packages/linter/build/xyo-lint check project.sb3
```

The implicit `check` form works too, and accepts raw `project.json` files or directories:

```sh
./packages/linter/build/xyo-lint project.sb3
./packages/linter/build/xyo-lint projects/
```

Run only bugs and smells, and write JSON to a file:

```sh
./packages/linter/build/xyo-lint --detectors bugs,smells --format json -o report.json project.sb3
```

Run selected finders on every project under a directory, writing CSV:

```sh
./packages/linter/build/xyo-lint check -d endless_recursion,message_never_sent -f csv projects/
```

Extract all metrics, or only a few:

```sh
./packages/linter/build/xyo-lint stats --metrics all --format csv project.sb3
./packages/linter/build/xyo-lint metrics -m block_count,statement_count,halstead_volume project.sb3
```

Discover available finder and metric names:

```sh
./packages/linter/build/xyo-lint list all
./packages/linter/build/xyo-lint list bugs
./packages/linter/build/xyo-lint list smells
./packages/linter/build/xyo-lint list perfumes
./packages/linter/build/xyo-lint list metrics
```

Issue findings do not change the exit code: `check` exits `0` when analysis succeeds, and `1` only for CLI errors, unreadable inputs, or malformed projects. See the [CLI Reference](/lint/cli/) for every command, flag, and output schema.

## Use it as a library

`xyo-lint` is a CMake project. From another CMake build, add it as a subdirectory and link the `xyo::lint` alias target:

```cmake
add_subdirectory(path/to/packages/linter)
target_link_libraries(my_app PRIVATE xyo::lint)
```

Then include `"xyo_lint/linter.hpp"` and call into `xyo::lint`:

```cpp
#include "xyo_lint/linter.hpp"
#include <iostream>

int main(int argc, char** argv) {
    if (argc < 2) return 1;

    xyo::lint::Program program;
    std::string error;
    if (!xyo::lint::loadProgramFromFile(argv[1], program, &error)) {
        std::cerr << "load failed: " << error << "\n";
        return 1;
    }

    xyo::lint::LintOptions options;
    options.detectors = "bugs,smells";
    auto result = xyo::lint::lintProgram(program, options);
    std::cout << xyo::lint::formatIssuesConsole(program, result);
    return 0;
}
```

See the [API Reference](/lint/api/) for all loading functions, analysis options, formatters, and AST helpers.

## Explore the rules and metrics

- [Rules](/lint/rules/) — all 47 bug finders, 44 smell finders, and 29 perfume finders.
- [Metrics](/lint/metrics/) — all 63 metrics with definitions and formulas.

## Relation to the wider xyo toolchain

Like [xyo-fmt](/formatter/) and [xyo-optimizer](/optimizer/), `xyo-lint` is a standalone CMake package that reads `.sb3` and `project.json` files without the xyo runtime. Build it standalone when you want linting and metrics without execution; link `xyo::lint` when you want to integrate analysis in a C++ tool.
