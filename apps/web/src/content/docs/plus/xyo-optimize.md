---
title: xyo optimize
description: Apply all static Scratch optimization passes and minify into a new .sb3 file.
---

`xyo optimize` is the strongest static optimizer in xyo+, powered by [xyo-optimizer](/optimizer/). It writes a new `.sb3` file without running the project; the output opens unchanged in Scratch, TurboWarp, and xyo.

```text
xyo optimize <in.sb3> [-o out.sb3] [--report] [--aggressive]
             [--no-warp] [--no-inline-temps] [--no-inline-procs]
             [--no-unroll] [--no-fold] [--no-recurrence] [--no-minify]
             [--unroll-non-warp] [--warp-min N] [--unroll-limit N]
             [--unroll-body-limit N] [--inline-limit N] [--max-blocks N]
```

Without `-o`, the output is written to `<in>.opt.sb3`. Run the original and optimized projects under the same inputs to confirm behavior before distributing the result.

## What it does

In one preset, `xyo optimize`:

1. Promotes yield-free, loop-using procedures to warp mode.
2. Inlines single-write temporary variables and small non-recursive procedures.
3. Folds constant expressions.
4. Unrolls small constant-count loops.
5. Collapses linear-recurrence loops into guarded O(log N) matrix exponentiation.
6. Minifies the resulting `.sb3` archive.

## Options

| Option | Effect |
| --- | --- |
| `-o out.sb3` | Output file path (default `<in>.opt.sb3`). |
| `--report` | Print the per-pass rewrite log to stderr. |
| `--aggressive` | Let the minify step also drop unused variables, lists, and broadcasts. |
| `--no-warp` | Disable warp promotion. |
| `--no-inline-temps` | Disable temporary-variable inlining. |
| `--no-inline-procs` | Disable procedure inlining. |
| `--no-unroll` | Disable constant loop unrolling. |
| `--no-fold` | Disable constant folding. |
| `--no-recurrence` | Disable linear-recurrence matrix exponentiation. |
| `--no-minify` | Skip the final minify step. |
| `--unroll-non-warp` | Also unroll non-warp loops (changes frame/yield timing). |
| `--warp-min N` | Minimum procedure size in blocks to warp-promote (default `2`). |
| `--unroll-limit N` | Largest constant trip count to unroll (default `64`). |
| `--unroll-body-limit N` | Largest loop-body size in blocks to unroll (default `64`). |
| `--inline-limit N` | Largest procedure body in blocks to inline (default `64`). |
| `--max-blocks N` | Ceiling on post-rewrite blocks per target to guard against runaway unrolling (default `30000`). |

## Examples

```sh
# Optimize with full preset and print a report
xyo optimize game.sb3 -o game.opt.sb3 --report

# Optimize aggressively without unrolling loops
xyo optimize game.sb3 --aggressive --no-unroll
```
