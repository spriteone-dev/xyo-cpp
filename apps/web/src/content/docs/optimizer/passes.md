---
title: Passes
description: Every static optimization and minification pass in xyo-optimizer, and when each one runs.
---

`xyo-optimizer` rewrites `.sb3` projects statically: it parses the project, lowers it through `xyo-mir`, rewrites the block tree, and writes a new `.sb3`. It never executes the project.

Two presets cover most uses:

| Preset | Passes | Typical use |
| --- | --- | --- |
| `rewrite` | Warp promotion, temporary-variable inlining | Make a project mechanically easier for a player to run fast, changing as little else as possible |
| `optimize` | All passes below, plus minify (`defaultOptimizeOptions()`) | Smallest, fastest static output in one step |

Individual passes can be enabled or disabled in the library API (`Sb3RewriteOptions` in `xyo_optimizer/sb3_rewrite.hpp`); the CLI exposes `--no-*` switches for each one. See the [API Reference](/optimizer/api/).

## Warp promotion

A procedure that contains a loop but contains no operation that can yield (no waits, no broadcasts-and-wait, no screen-refresh yields) is marked `warp="true"`. In Scratch and TurboWarp, warp mode lets the loop run to completion without yielding to the frame scheduler between iterations, which is the single largest speedup available for compute-heavy custom blocks.

Only procedures at or above `warpMinBlocks` are promoted (default 40 for `rewrite`, 2 for `optimize`), so trivial procedures are left alone. Disable with `--no-warp`.

## Temporary-variable inlining

Scratch programs often stash a computed value in a variable, then immediately test it:

```text
set [temp] to ((x) > (y))
if <(temp) = [true]> then ...
```

When a variable is written exactly once and then read exactly once, in the immediately following condition, the optimizer substitutes the defining expression at the read site and removes the variable. The result is one expression instead of a store/load pair. Disable with `--no-inline-temps`.

## Non-recursive procedure inlining

A small procedure call is expanded at the call site when it is safe to do so:

- The procedure is not recursive, directly or mutually (recursion is detected over the whole call graph and excluded).
- The body contains no `control_stop` and no `procedures_return`, so control flow stays inside the expanded body.
- The body is at most `inlineLimitBlocks` blocks (default 64).
- Arguments may only be substituted when they are literals or stable pure expressions — expressions that cannot change value while the body runs because the body does not write the variables or lists they read, and contains no procedure calls or broadcasts.
- A warp procedure (one containing a loop) is never expanded into a non-warp context, because that would change where the script yields.

Disable with `--no-inline-procs`.

## Constant loop unrolling

A `control_repeat` whose count is a compile-time constant (after Scratch rounding, between 0 and `unrollLimit`, default 64) is expanded into that many copies of its body — but only the innermost such loop in a single pass, so nested loops are not exploded recursively.

Guardrails keep the output bounded:

- The body must be at most `unrollBodyLimit` blocks (default 64).
- Unrolling applies in warp contexts only by default; `--unroll-non-warp` also unrolls elsewhere (note this changes where the script yields to the frame scheduler).
- Expansion stops once a target would exceed `maxBlocks` blocks (default 30,000).

Disable with `--no-unroll`.

## Scratch-exact UTF-16 constant folding

An operator expression whose inputs are all literals is evaluated at optimization time and replaced by the resulting literal. Folding uses Scratch's own cast and arithmetic semantics — the same implementation `xyo-mir` ships — so a folded value is bit-for-bit the value the expression would have produced at runtime:

- Numbers are folded only when the result is a finite integer, so no precision is silently lost.
- Booleans are folded only in truthy contexts (conditions, `and`/`or`/`not` operands).
- Strings are measured and indexed in **UTF-16 code units**, exactly as Scratch (a JavaScript string under the hood) counts them: a character outside the Basic Multilingual Plane counts as 2 units for `length of`, `letter of`, and `contains`. Folding never guesses with byte counts or code points.

Disable with `--no-fold`.

## Linear recurrence elimination (O(log N))

Some loops do nothing but update a few variables affinely — Fibonacci is the classic shape:

```text
repeat (n) {
  set [t] to ((a) + (b))
  set [a] to (b)
  set [b] to (t)
}
```

When a `control_repeat` body consists only of `set`/`change` statements whose right-hand sides are affine combinations of the state variables with integer coefficients, the optimizer rewrites the loop as a matrix exponentiation by squaring: the (k+1)×(k+1) augmented matrix is raised to the iteration count in O(log N) block executions instead of O(N).

- One variable updated by a constant (`change x by c`) collapses to the closed form `x + c * n` in O(1).
- Up to four state variables are supported, including bodies that also take `mod m` (positive integer literal or read-only variable) at each step, as long as every state value provably stays in `[0, m)`.
- The rewrite is **guarded**: the generated code checks at runtime that the iteration count, initial values, and coefficients are inside the proven exact-integer domain (all intermediates must be integers exactly representable in binary64). If the guard fails, execution falls back to the original loop unchanged.
- Generated temporaries are named `__xyo_rec_*`.

Disable with `--no-recurrence`.

## Lossless minify

Minification rewrites `project.json` and the ZIP archive directly, without touching script meaning:

- **ZIP deflate compression** of entries at level 9 by default (`--level N` to change, `--store` to disable).
- **ID compaction**: block and comment IDs are reassigned to short IDs, following TurboWarp's `tw-compress-sb3` convention. (`--keep-ids` to preserve them.)
- **Unreferenced asset removal**: ZIP entries that `project.json` no longer references are dropped. (`--keep-assets` to keep them.)
- **Unreachable block removal**: blocks not reachable from any top-level stack, and comments attached only to them, are dropped. (`--keep-orphans` to keep them.)

These default steps are lossless and reversible in effect: the minified project behaves identically and remains fully editable. Two minify steps are opt-in and lossy:

- `--strip-comments` removes all project comments.
- `--aggressive` removes unused variables, lists, and broadcasts (next section).

## Aggressive pruning (`--aggressive`)

With `--aggressive`, the optimizer also deletes variables, lists, and broadcasts that no reachable script reads or writes. Usage is determined from `xyo-mir`'s dependency analysis over the lowered project, so references from any script — including through custom-block calls — count as uses.

This step is **not reversible**: a pruned variable that you later want to edit back into a script is gone. Apply it to a copy, and keep the original as your editing source. In `rewrite`/`optimize`, `--aggressive` implies the minify step runs as well.
