---
title: xyo aot
description: Precompile a Scratch project ahead of time into a standalone executable or object file.
---

`xyo aot` precompiles every script of a Scratch project ahead of time (experimental). Progress is printed to stderr.

```text
xyo aot <project.sb3> (-o <out> | --obj <file>) [--no-progress]
```

AOT is never used implicitly — only executables built with `xyo aot -o` or runs with `--aot <file>` use precompiled code.

## Options

| Option | Effect |
| --- | --- |
| `-o <out>` | Write a standalone executable with the project and compiled object appended to it. Run `./<out>` to open it in a window, or `./<out> run` for headless execution (accepts `--headless`, `--window`, `--scale`, `--fps`, `--turbo`, `--danger`, etc.). |
| `--obj <file>` | Write only the compiled object file, to be loaded explicitly with `xyo run --aot <file>` or `xyo test --aot <file>`. |
| `--no-progress` | Silence the progress log (`XYO_AOT_PROGRESS=0`). |

## Target CPU tuning

Set `XYO_AOT_TARGET_CPU=native` to tune generated code for the build machine instead of the portable baseline. The resulting binary will only run on compatible CPUs.

## Examples

```sh
# Build a standalone executable
xyo aot game.sb3 -o game
./game          # play in a window
./game run      # run headlessly

# Build an object file and load it later
xyo aot game.sb3 --obj game.o
xyo run game.sb3 --aot game.o
```
