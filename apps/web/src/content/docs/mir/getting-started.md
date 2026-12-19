---
title: Getting Started
description: Build the xyo-mir C++20 CLI with CMake and inspect a Scratch counter's intermediate representation.
---

`xyo-mir` is a standalone C++20 library. You need CMake, Ninja, a C++20 compiler, and zlib. Open a terminal at the root of the repository, then build the library and CLI:

## Build

```sh
cmake -S packages/xyo-mir -B packages/xyo-mir/build -G Ninja
cmake --build packages/xyo-mir/build
```

This builds the static library (`xyo::mir`) and the `xyo-mir` CLI at `packages/xyo-mir/build/xyo-mir`. Use the included counter project to see what happens when the green flag is clicked.

## Inspect the counter

```sh
./packages/xyo-mir/build/xyo-mir lower packages/xyo-mir/examples/counter.native.sb3
```

The output starts with `module "counter.native" v2`. Look for `counter done` in the broadcast list, then scroll down to the scripts to see where the message is used. Add `--opt` to run the optimization pipeline before printing, or `--format json` to emit the MIR JSON instead of text. Use `-o <PATH>` (or `--output <PATH>`) to write to a file.

## Check the MIR

```sh
./packages/xyo-mir/build/xyo-mir verify packages/xyo-mir/examples/counter.native.sb3
```

You should see `ok: counter.native (2 targets)`. This confirms that the generated MIR passes the verifier. It doesn't run the project.

## Optimize and print

```sh
./packages/xyo-mir/build/xyo-mir opt packages/xyo-mir/examples/counter.native.sb3
./packages/xyo-mir/build/xyo-mir print packages/xyo-mir/examples/counter.native.sb3 --opt
```

`opt` runs all optimization passes on a MIR JSON file (or directly on a `.sb3` / `project.json`), prints optimization statistics to stderr, and emits JSON by default (`--format text` for human-readable output). `print` pretty-prints a module in human-readable form.

## Trace script dependencies

```sh
./packages/xyo-mir/build/xyo-mir deps packages/xyo-mir/examples/counter.native.sb3
```

Find the script with `"kind": "green_flag"` in the JSON output. Compare its `reads` and `writes` with those of the other scripts to see which data they share. Add `--dot` for a Graphviz DOT conflict graph instead of JSON.

Try the same commands with your own `.sb3` file by replacing the sample path.

## Use it as a library

`xyo-mir` is a CMake project. From another CMake build, add it as a subdirectory and link the `xyo::mir` alias target:

```cmake
add_subdirectory(path/to/packages/xyo-mir)
target_link_libraries(my_app PRIVATE xyo::mir)
```

See the [API Reference](/mir/api/) for the public headers and the [Architecture](/mir/architecture/) page for how the layers fit together.
