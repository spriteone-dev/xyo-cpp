---
title: xyo+
description: The unified xyo command — runtime, IR analysis, static optimization, and a desktop launcher in one Scratch toolchain.
template: splash
hero:
  title: xyo+
  tagline: One command for running, analyzing, and optimizing Scratch projects
  actions:
    - text: Getting Started
      link: /plus/getting-started/
      icon: right-arrow
  image:
    html: '<img src="/logos/xyo-plus.svg" width="512" height="512" alt="" />'
---

`packages/plus` is the home of the unified **`xyo`** command. Instead of building and keeping track of several executables, one program combines the pieces of the xyo toolchain:

| Part | Package | What it does |
| --- | --- | --- |
| Runtime | [`xyo-cpp`](/vm/) | Runs Scratch projects headlessly or in a window, with an interpreter, LLVM JIT, parallel scheduling, and AOT compilation. |
| IR and analysis | [`xyo-mir`](/mir/) | Parses projects into structured intermediate representations for static analysis and transformation. |
| Static optimizer | [`xyo-optimizer`](/optimizer/) | Rewrites `.sb3` files without running them — warping, inlining, constant folding, loop unrolling, recurrence folding, and minification. |
| Desktop launcher | Qt Quick GUI | Browse projects by their stage thumbnails, run them, or export a standalone AOT executable, all from one window. |

The same `xyo` binary drives every workflow:

- Run a project headlessly or with graphics: `xyo run`, `xyo play`
- Check projects against `pass`/`fail` fixtures: `xyo test`
- Inspect a project without running it: `xyo analyze`, `xyo dump`
- Produce a smaller or faster copy of a project: `xyo optimize`, `xyo rewrite`, `xyo minify`
- Precompile a project ahead of time: `xyo aot`, or load an object with `--aot`
- Compile a single script to WebAssembly: `xyo wasm`
- Open the graphical project launcher: `xyo gui`

Because the optimizer output is a plain `.sb3` file, optimized projects open unchanged in Scratch, TurboWarp, and xyo. And because the runtime and analysis share the same IR layers, an observation made by `analyze` describes the same scripts that `run` executes.

## Start here

- [Getting Started](/plus/getting-started/) — build `xyo` from `packages/plus` with CMake and Ninja, then run, analyze, and optimize a first project.
- [CLI Reference](/plus/cli/) — every subcommand and the key runtime flags.
- [Desktop Launcher](/plus/launcher/) — the Qt Quick project browser, its AOT actions, and how to verify it automatically.

## The sibling packages

- [xyo-cpp](/vm/) runs Scratch projects.
- [xyo-blocks](/blocks/) renders Scratch blocks.
- [xyo-mir](/mir/) turns Scratch scripts into an intermediate representation for analysis.
- [xyo-optimizer](/optimizer/) makes smaller copies of Scratch projects.
- [xyo-fmt](/fmt/) previews a tidier layout for Scratch scripts.
