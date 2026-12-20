---
title: xyo rewrite
description: Apply lightweight mechanical rewrites (warp promotion and temporary-variable inlining) to a Scratch project.
---

`xyo rewrite` applies the lighter, mechanical rewrite preset — warp promotion and temporary-variable inlining — to put scripts into a shape that optimizers and the JIT handle more easily.

```text
xyo rewrite <in.sb3> [-o out.sb3] [--no-warp] [--no-inline-temps]
            [--warp-min N] [--report] [--minify] [--aggressive]
```

Without `-o`, the output is written to `<in>.opt.sb3`. For the full static optimization pipeline (constant folding, loop unrolling, procedure inlining, recurrence folding, and minify), use [`xyo optimize`](/plus/xyo-optimize/).

## Options

| Option | Effect |
| --- | --- |
| `-o out.sb3` | Output file path (default `<in>.opt.sb3`). |
| `--no-warp` | Disable warp promotion. |
| `--no-inline-temps` | Disable temporary-variable inlining. |
| `--warp-min N` | Minimum procedure size in blocks to warp-promote (default `40`). |
| `--report` | Print the rewrite log to stderr. |
| `--minify` | Also run the minifier on the output. |
| `--aggressive` | When combined with `--minify`, also drop unused variables, lists, and broadcasts. |

## Examples

```sh
xyo rewrite project.sb3 -o project.rewritten.sb3 --report
xyo rewrite project.sb3 --warp-min 20 --minify
```
