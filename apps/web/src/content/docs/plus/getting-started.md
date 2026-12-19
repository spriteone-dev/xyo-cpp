---
title: Getting Started
description: Build the unified xyo command from packages/plus, then run, test, analyze, optimize, and launch a Scratch project.
---

`packages/plus` builds the single **`xyo`** command that combines the [xyo-cpp runtime](/vm/), the [xyo-mir](/mir/) analysis IR, and the [xyo-optimizer](/optimizer/) static `.sb3` optimizer, plus the Qt Quick desktop launcher. You need CMake, Ninja, and a C++20 compiler. Windowed playback (`play`) and the launcher (`gui`) additionally need SDL2 and Qt 6 in the build; the headless commands do not.

## Build

Open a terminal at the root of the repository, then configure and build `packages/plus`:

```sh
cmake -S packages/plus -B packages/plus/build -G Ninja
cmake --build packages/plus/build
```

This produces the unified executable at `packages/plus/build/xyo`. The examples below use that path; if you built elsewhere, substitute your own binary path (or put the binary on your `PATH` and call it `xyo`).

## Run a project

Take any `.sb3` file — for example one you saved from Scratch with **File → Save to your computer** — and run it headlessly for a fixed number of frames:

```sh
./packages/plus/build/xyo run project.sb3 --frames 300
```

To watch it in a window instead (requires an SDL2 build):

```sh
./packages/plus/build/xyo play project.sb3
```

By default `run` starts in the interpreter and JIT-compiles scripts that turn hot (**HotSpot**). Force a different mode with `--jit=eager` (compile everything at spawn, used by the tests) or `--jit=off` (interpreter only). See the [CLI Reference](/plus/cli/) for `--mega`, `--danger`, `--fps`, `--print-list`, and the other runtime flags.

## Test a project

Projects that report results with `say` blocks (`pass …`, `fail …`, `end`) can be checked directly. Pass a single fixture or a whole directory of `.sb3`/`.sb2` files:

```sh
./packages/plus/build/xyo test project.sb3
./packages/plus/build/xyo test tests/fixtures/execute
```

`test` defaults to eager JIT and exits non-zero if any assertion fails or a file never reaches `end`.

## Analyze a project

Inspect a project without running it — script dependencies, a possible parallelism conflict graph, warp candidates, and (with `--complexity`) a static Big-O estimate:

```sh
./packages/plus/build/xyo analyze project.sb3
./packages/plus/build/xyo analyze project.sb3 --complexity --dot conflict-graph.dot
```

`--dot` writes the worker-safe scripts' conflict graph as Graphviz DOT, `--top N` limits the number of conflict keys shown (default 20), and `--scripts N` limits the script table (`0` shows all). Add `--type-flow` for the CFG/type-set fixed-point report.

## Optimize and minify

Rewrite a project so it runs faster, keeping the original intact by writing to a new file:

```sh
./packages/plus/build/xyo optimize project.sb3 -o optimized.sb3 --report
```

`optimize` applies warp promotion, temporary-variable and procedure inlining, constant folding, constant-loop unrolling, and guarded matrix exponentiation of linear recurrences, then minifies. Without `-o`, the output is `project.opt.sb3`. Use `rewrite` for the lighter mechanical passes only (warp promotion and temporary inlining), and `minify` when you only want the file smaller:

```sh
./packages/plus/build/xyo rewrite project.sb3 -o rewritten.sb3 --report
./packages/plus/build/xyo minify project.sb3
```

`minify` without `-o` writes `project.min.sb3`: ZIP deflate, shortened block/comment IDs, and removal of unreferenced assets and unreachable blocks. `--aggressive` also removes unused variables, lists, and broadcasts; `--strip-comments` removes comments. The result is a plain `.sb3` that still opens in Scratch and TurboWarp — see [xyo-optimizer](/optimizer/) for what each pass does.

## Open the launcher

Finally, browse your projects graphically — `xyo` with no arguments, or explicitly:

```sh
./packages/plus/build/xyo gui path/to/projects
./packages/plus/build/xyo
```

The launcher shows each project as a card with its stage thumbnail, runs projects on double-click or Enter, and can run or export AOT builds. Thumbnails are cached under `~/.cache/xyo/thumbs`, and `XYO_PROJECT_DIR` sets the startup folder. See the [Desktop Launcher](/plus/launcher/) page for details.

## Next steps

- [CLI Reference](/plus/cli/) — every subcommand (`run`, `play`, `test`, `aot`, `analyze`, `optimize`, `rewrite`, `minify`, `gui`, `wasm`) and the key runtime flags.
- [Desktop Launcher](/plus/launcher/) — project browsing, thumbnails, AOT Run/Export, and automated verification.
- [xyo-cpp](/vm/getting-started/) and [xyo-mir getting started](/mir/getting-started/) — go deeper on the runtime and the IR library behind the unified command.
