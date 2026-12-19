---
title: Getting Started
description: Build the standalone xyo-optimizer C++20 CLI and optimize or minify a Scratch project.
---

`xyo-optimizer` is a standalone C++20 package. You need CMake, Ninja, a C++20 compiler, and zlib. From the root of the repository, build the library and CLI:

## Build

```sh
cmake -S packages/optimizer -B packages/optimizer/build -G Ninja
cmake --build packages/optimizer/build
```

This builds the static library (`xyo::optimizer`) and the `xyo-optimizer` CLI at `packages/optimizer/build/xyo-optimizer`. The package depends only on `xyo-mir` — no xyo runtime, no GC, and no LLVM are involved.

## Quickstart

All three subcommands take an input `.sb3` and an optional `-o`/`--output` path. Without `-o`, `optimize` and `rewrite` write `<name>.opt.sb3` next to the input, and `minify` writes `<name>.min.sb3`.

Apply every optimization pass, then minify:

```sh
./packages/optimizer/build/xyo-optimizer optimize project.sb3 -o project.opt.sb3
```

Apply only the conservative mechanical rewrites (warp promotion and temporary-variable inlining):

```sh
./packages/optimizer/build/xyo-optimizer rewrite project.sb3 -o project.rewritten.sb3
```

Shrink the file without changing any script:

```sh
./packages/optimizer/build/xyo-optimizer minify project.sb3 -o project.min.sb3
```

Add `--report` to `optimize`/`rewrite` to print one line per rewrite decision to stderr, and `--aggressive` to also prune unused variables, lists, and broadcasts. The full flag list is in the [API Reference](/optimizer/api/#cli).

The output is an ordinary `.sb3` file. Open it in Scratch, TurboWarp, or xyo and compare it against the original with the same inputs.

## Use it as a library

`xyo-optimizer` is a CMake project. From another CMake build, add it as a subdirectory and link the `xyo::optimizer` alias target:

```cmake
add_subdirectory(path/to/packages/optimizer)
target_link_libraries(my_app PRIVATE xyo::optimizer)
```

Then include `"xyo_optimizer/sb3_rewrite.hpp"` or `"xyo_optimizer/sb3_minify.hpp"` and call into `xyo::optimizer` — see the [API Reference](/optimizer/api/) for every option, stat field, and function.

## Relation to xyo

The `xyo optimize` and `xyo minify` subcommands in `packages/plus` (the xyo-cpp application) use this library directly: same options, same stats, same output. Build `packages/optimizer` standalone when you want the optimizer without the runtime; build `packages/plus` when you want optimization and execution in one binary.
