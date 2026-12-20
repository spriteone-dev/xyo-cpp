---
title: Runtime Flags
description: Shared JIT, scheduling, memory, and string flags accepted by xyo run and xyo test.
---

These flags are shared across runtime subcommands ([`xyo run`](/plus/xyo-run/) and [`xyo test`](/plus/xyo-test/)). Most have environment-variable equivalents; CLI flags take precedence over the environment.

## JIT mode: `--jit=hotspot|eager|off`

Environment equivalent: `XYO_JIT_MODE` (`XYO_JIT_DISABLE=1` forces the interpreter).

| Mode | Meaning |
| --- | --- |
| `hotspot` | Start in the interpreter; JIT-compile scripts once they turn hot (or contain a long-running top-level loop). Default for window mode (`--window` / `xyo play`). |
| `eager` | Compile every script at spawn. Intended for tests and benchmarks. |
| `off` | Interpreter only. |

## Mega preset: `--mega` / `--no-mega`

Environment equivalent: `XYO_JIT_MEGA=1` / `0`.

When no JIT mode is specified, headless `xyo run` and `xyo test` default to the **Mega** preset — the strongest eager-LLVM profile, enabling stackless continuations so yielding non-warp scripts and recursive procedures also run as compiled coroutines. Any explicit choice (`--no-mega`, `XYO_JIT_MODE`, `--jit`, `--block-count`, or `--window`) returns to the conventional path.

## Danger mode: `--danger`

Environment equivalent: `XYO_DANGER=1` (off by default).

Normally, a warp script that runs for more than 500 ms of thread time yields so other threads and drawing can proceed. `--danger` removes that per-thread time budget so pure computation loops run to completion without yielding. Waiting constructs (`wait`, `wait until`, `broadcast and wait`) still yield. Intended for measurement and conversion checks only — interactive apps may appear to hang.

## Other runtime flags

| Flag / variable | Effect |
| --- | --- |
| `--jit-lazy auto\|on\|off` (`XYO_JIT_LAZY_MODE`) | Lazy per-procedure compilation inside HotSpot/Eager. `auto` (default) picks lazy compilation for large scripts with few direct calls; `on` compiles procedures on first call; `off` compiles everything up front with O3. |
| `--list-limit N` (`XYO_LIST_LIMIT=N`) | Cap list length. `0` (default) is unlimited (matching TurboWarp); `200000` matches Scratch's limit. |
| `--block-count` (`XYO_BLOCK_COUNT=1`) | Print the exact interpreter block count at exit. Incompatible with `--aot` and Mega. |
| `--string-storage rope\|flat\|append-log` (`XYO_STRING_STORAGE`) | String representation for joins: `rope` (default), `flat`, or `append-log`. |
| `--string-leaf utf16\|latin1` (`XYO_STRING_LEAF`) | Leaf encoding: `utf16` (default) or `latin1`. |
| `--string-short-intern on\|off` (`XYO_STRING_SHORT_INTERN=1`) | Intern short (2–4 unit) ASCII strings in a bounded cache (default `off`). |
| `--opt-all` (`XYO_OPT_ALL=1`) | Enable opt-in optimizations in the current working tree without overriding individually set `XYO_*` variables. |
