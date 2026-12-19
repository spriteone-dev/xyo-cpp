---
title: CLI Reference
description: Every subcommand of the unified xyo command from packages/plus, and the key runtime flags that select JIT, scheduling, and limits.
---

The executable built from `packages/plus` is the single **`xyo`** command. It combines the [xyo-cpp runtime](/vm/), the [xyo-mir](/mir/) IR/analysis layer, and the [xyo-optimizer](/optimizer/) static `.sb3` rewrites. Run `xyo` with no arguments to open the [desktop launcher](/plus/launcher/), or `xyo gui [dir]` to open it in a specific folder.

Almost every subcommand takes a Scratch project as its first argument — a `.sb3` file (`.sb2` files are also accepted where a project is loaded). Options can generally be given in any order after the subcommand.

## Run projects

### `xyo run`

Run a project headlessly (no window):

```text
xyo run <project.sb3> [--frames N] [--aot obj] [--jit hotspot|eager|off]
        [--jit-lazy auto|on|off] [--danger] [--block-count]
        [--fps N] [--print-list NAME]
        [--hot-save FILE] [--hot-load FILE] [--hot-save-frame N]
```

| Option | Effect |
| --- | --- |
| `--frames N` | Stop after `N` steps. Without it, the project runs until its threads finish. |
| `--fps N` | Pace each step to `1/N` seconds (the scratch-vm default is 30 fps). `0`, the default, means run as fast as possible. |
| `--print-list NAME` | Print each not-yet-printed element of the stage list `NAME` to stdout, one per line, once per frame. Other log output goes to stderr. Useful for observing projects headlessly. |
| `--aot obj` | Load a precompiled AOT object (see `xyo aot`) for this project instead of JIT-compiling it. |
| `--hot-save FILE` | Save an interpreter checkpoint (also on F5 / at exit in `play`). |
| `--hot-load FILE` | Resume from a checkpoint saved with `--hot-save`. |
| `--hot-save-frame N` | Save a checkpoint and exit after `N` frames. |
| `--block-count` | Print the exact interpreter block count (`XYO_BLOCK_COUNT=1`). Cannot be combined with `--aot` — AOT code cannot be counted exactly. |

### `xyo play`

Run a project in an SDL2 window, with monitors, speech bubbles, pen, audio, and mouse/keyboard input:

```text
xyo play <project.sb3> [--scale N] [--turbo] [--fps N]
        [--gpu-realtime ray|path] [--danger] [--block-count]
        [--high-quality-pen] [--render-scale N]
        [--hot-save FILE] [--hot-load FILE] [--hot-save-frame N]
        [--print-list NAME]
```

| Option | Effect |
| --- | --- |
| `--scale N` | Window/render scale. |
| `--turbo` | Turbo mode: run as fast as possible rather than pacing to the project frame rate. |
| `--render-scale N` | Internal render scale from 0.25 to 1.0 (`XYO_RENDER_SCALE`), using a DLSS-style upscaler below 1.0; `1.0` is a byte-identical passthrough. |
| `--high-quality-pen` | Draw the pen layer at display pixel resolution (`XYO_HIGH_QUALITY_PEN=1`). |
| `--gpu-realtime ray\|path` | Experimental GPU compute rendering for ray/path projects. |

Set `XYO_PLAY_PROFILE=/path/to/log.csv` to write a per-frame profile log.

## Test projects

### `xyo test`

```text
xyo test <fixture.sb3|dir> [--aot obj] [--jit hotspot|eager|off]
        [--jit-lazy auto|on|off] [--danger]
```

Runs a fixture — or every `.sb3`/`.sb2`/`.sb` file in a directory — and tallies the assertions reported through `say` blocks: `pass …` and `fail …` count as assertions, `end` marks completion. It prints a `not ok` line per failing file and a summary (`N files, P passed, F failed; assertions: …`), exiting non-zero if anything failed or never reached `end`.

Unless you pass `--jit` (or set `XYO_JIT_MODE`), `test` defaults to **eager** JIT, unlike `run`, because its purpose is comparing the fully compiled path against the interpreter.

## Precompile ahead of time

### `xyo aot`

```text
xyo aot <project.sb3> (-o <out> | --obj <file>) [--no-progress]
```

Precompiles every script ahead of time (experimental; progress goes to stderr). With `-o`, it writes a standalone executable with the project and object appended to it — run `./app` to play it, `./app run` for headless execution. With `--obj`, it writes only the object file, which you load explicitly with `--aot` on `run`/`test`/`play`. AOT is never used implicitly: only `xyo aot` output and `--aot` select it. `--no-progress` silences the progress log (`XYO_AOT_PROGRESS=0` does the same). Set `XYO_AOT_TARGET_CPU=native` to tune for the build machine instead of the portable baseline; the result then only runs on compatible CPUs.

## Inspect a project

### `xyo analyze`

Analyze a project without executing it:

```text
xyo analyze <project.sb3> [--dot out.dot] [--top N] [--scripts N]
        [--type-flow] [--complexity]
```

| Option | Effect |
| --- | --- |
| `--dot FILE` (or `-o FILE`) | Write the conflict graph of worker-safe scripts as Graphviz DOT. |
| `--top N` | Number of conflict keys to display (default 20). |
| `--scripts N` | Number of rows in the script table; `0` shows all of them. |
| `--type-flow` | Append a CFG/type-set fixed-point report (per-script nodes, loop latches, known writes, barriers, and procedure-effect summaries). The type sets are conservative candidates, not a basis for removing runtime guards. |
| `--complexity` | Append the static complexity estimate (Big-O) for the project's loops. |

The report covers total blocks (with unreachable/shadow blocks counted separately), read/write sets and the keys that force scripts to run serially, warp-promotion candidates, and loop anti-patterns.

### `xyo dump`

```text
xyo dump <project.sb3>
```

Loads the project and prints its structure without running it, like a one-shot inspection.

## Rewrite a project

None of these commands run the project; each writes a new `.sb3` file. Run the original and the output under the same inputs to confirm behavior before distributing the result.

### `xyo optimize`

The strongest static optimizer — all rewrite passes plus minify, in one preset:

```text
xyo optimize <in.sb3> [-o out.sb3] [--report] [--aggressive]
        [--no-warp] [--no-inline-temps] [--no-inline-procs]
        [--no-unroll] [--no-fold] [--no-recurrence] [--no-minify]
        [--unroll-non-warp] [--warp-min N]
        [--unroll-limit N] [--unroll-body-limit N]
        [--inline-limit N] [--max-blocks N]
```

It promotes yield-free loop-using procedures to warp mode, inlines one-write temporary variables and small non-recursive procedures, folds constant expressions, unrolls small constant loops, collapses linear-recurrence loops into a guarded O(log N) matrix exponentiation, and minifies. Without `-o`, the output is `<in>.opt.sb3`.

| Option | Effect |
| --- | --- |
| `--report` | Print the per-pass rewrite log to stderr. |
| `--aggressive` | Let the minify step also drop unused variables, lists, and broadcasts. |
| `--no-warp` / `--no-inline-temps` / `--no-inline-procs` / `--no-unroll` / `--no-fold` / `--no-recurrence` / `--no-minify` | Disable that pass (or, for `--no-minify`, the final minify). |
| `--unroll-non-warp` | Also unroll non-warp loops. This changes frame/yield timing, so the output may not behave identically. |
| `--warp-min N` | Minimum procedure size (blocks) to warp-promote. `optimize` defaults to 2 — every procedure except an empty loop. |
| `--unroll-limit N` | Largest constant trip count to unroll (default 64). |
| `--unroll-body-limit N` | Largest loop-body size (blocks) to unroll (default 64). |
| `--inline-limit N` | Largest procedure body (blocks) to inline (default 64). |
| `--max-blocks N` | Ceiling on post-rewrite blocks per target, as a guard against unrolling runaway (default 30000). |

### `xyo rewrite`

The lighter, mechanical preset only — warp promotion and temporary-variable inlining, to put scripts into a shape optimizers (and the JIT) find easier:

```text
xyo rewrite <in.sb3> [-o out.sb3] [--no-warp] [--no-inline-temps]
        [--warp-min N] [--report] [--minify] [--aggressive]
```

Without `-o`, the output is `<in>.opt.sb3`. `--warp-min N` defaults to 40 blocks. `--minify` additionally runs the minifier (and `--aggressive` its unused-variable/list/broadcast pruning).

### `xyo minify`

Shrink a project losslessly:

```text
xyo minify <in.sb3> [-o out.sb3] [--aggressive] [--strip-comments]
        [--keep-ids] [--keep-assets] [--keep-orphans]
        [--level N] [--store]
```

Without `-o`, the output is `<in>.min.sb3` (the `.min` is inserted before `.sb3`). By default it deflate-compresses archive entries (`.json`/`.svg`/`.wav`/`.ttf`/`.otf`), shortens block and comment IDs, and drops unreferenced assets and unreachable blocks — all reversible losses of nothing the project uses.

| Option | Effect |
| --- | --- |
| `--level N` | ZIP compression level 0–9 (default 9); values are clamped to that range. |
| `--store` | Store entries uncompressed (level 0). The other steps still run. |
| `--keep-ids` | Preserve block and comment IDs. |
| `--keep-assets` | Keep assets that nothing references. |
| `--keep-orphans` | Keep unreachable blocks. |
| `--strip-comments` | Remove all project comments. |
| `--aggressive` | Also remove variables, lists, and broadcasts that nothing uses. |

Apply `--strip-comments` and `--aggressive` only to a copy: the removed material cannot be recovered from the output.

## Launch and compile out

### `xyo gui`

```text
xyo gui [dir]
```

Opens the [Qt Quick desktop launcher](/plus/launcher/) on `dir`, or on the startup folder when `dir` is omitted. Running `xyo` with no arguments does the same thing.

### `xyo wasm`

```text
xyo wasm <project.sb3> -o <out.wasm> [--script ID]
        [--backend binaryen|builtin] [--opt 0|1|2|3] [--metadata FILE]
```

Compiles one green-flag script of a project to a standalone WebAssembly module. The generated module imports `env.memory` and exports an `f(i32) -> i32` entry point over a slot array. `--backend` chooses the emitter (`binaryen` by default, or `builtin`); `--opt` sets the optimization level 0–3 (default 1). A metadata JSON file is written next to the output (`<out.wasm>.json` by default, or the path given to `--metadata`), recording the selected target and script.

The command requires exactly one supported green-flag script. If a project has several, select one with `--script TOP_ID` (the top block's ID); scripts containing blocks the wasm backend cannot lower are rejected rather than silently miscompiled — run those with `xyo run` instead.

## Key runtime flags

These flags are accepted by the subcommands noted, and mostly have environment-variable equivalents. CLI choices take precedence over the environment.

### JIT mode: `--jit=hotspot|eager|off`

`XYO_JIT_MODE` sets the same choice. `XYO_JIT_DISABLE=1` forces the interpreter.

| Mode | Meaning |
| --- | --- |
| `hotspot` (default for `run`/`play`) | Start in the interpreter; JIT-compile only scripts that turn hot (by invocation count, interpreted block count, size, or because they contain a long-running top-level loop). |
| `eager` (default for `test`) | Compile every script at spawn. Intended for tests and benchmarks. |
| `off` | Interpreter only. |

### Mega preset: `--mega` / `--no-mega`

`XYO_JIT_MEGA=1`/`0`. When no JIT mode is specified, `run` and `test` default to the Mega preset — the strongest eager-LLVM profile, which among other things enables stackless continuations so yielding non-warp scripts and recursive procedures also run as compiled coroutines. Any explicit choice — `--no-mega`, `XYO_JIT_MODE`, `--jit`, or `--block-count` — returns to the conventional path. `play`/`gui` are not covered by the preset.

### Danger mode: `--danger`

`XYO_DANGER=1`. Off by default. Normally a warp script that runs for more than 500 ms of thread time yields so other threads and drawing can proceed. `--danger` removes that per-thread time budget, so a pure computation loop runs to completion within one tick instead of yielding. This is for measurement and conversion checks only — the app can appear to hang. Waiting constructs (`wait`, `wait until`, `broadcast and wait`) still yield, so they still make progress and still terminate. Accepted by `run`, `play`, and `test`, and by AOT executables as `./app run --danger`. The flag is decided before execution starts; it cannot be toggled mid-run.

### Other runtime flags

| Flag / variable | Effect |
| --- | --- |
| `--jit-lazy auto\|on\|off` (`XYO_JIT_LAZY_MODE`) | Lazy per-procedure compilation inside HotSpot/Eager. `auto` (default) picks lazy compilation for large scripts with few direct procedure calls; `on` always compiles procedures on first call; `off` compiles everything up front with O3. Affects startup time, not AOT. |
| `--list-limit N` (`XYO_LIST_LIMIT=N`) | Cap list length. `0` (default) is unlimited, matching TurboWarp. Use `200000` to reproduce Scratch's limit: at the cap, `add` drops the item and `insert` becomes a no-op at the tail. Applies to the JIT inline path and AOT executables too. |
| `--block-count` (`XYO_BLOCK_COUNT=1`) | Print the exact interpreter block count at exit (`run`/`play`). Incompatible with `--aot` and with Mega. |
| `--string-storage rope\|flat\|append-log` (`XYO_STRING_STORAGE`) | String representation for joins: rope (default, O(1) append with lazy flattening), flat (eager contiguous copies), or append-log chunks. |
| `--string-leaf utf16\|latin1` (`XYO_STRING_LEAF`) | Leaf encoding: UTF-16 (default) or one byte per code unit for Latin-1 text. |
| `--string-short-intern on\|off` (`XYO_STRING_SHORT_INTERN=1`) | Intern short (2–4 unit) ASCII strings in a bounded cache. Default off. |
| `--opt-all` (`XYO_OPT_ALL=1`) | Turn on the opt-in optimizations in the current working tree's diff, without overriding individually set `XYO_*` variables. |

For the full list of environment variables — including profiling (`XYO_PROF=1`), hot-spot statistics (`XYO_HOT_STATS=1`), JIT IR dumps (`XYO_JIT_DUMP=1`), and parallel-scheduler controls (`XYO_PAR=0`) — run `xyo` with no recognized subcommand to print the built-in usage text, or see the [xyo-cpp](/vm/) documentation.
