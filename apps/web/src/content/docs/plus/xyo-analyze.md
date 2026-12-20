---
title: xyo analyze
description: Statically analyze a Scratch project for parallelism, serialization keys, warp candidates, and loop complexity.
---

`xyo analyze` inspects a Scratch project without executing it. It reports total blocks (counting unreachable and orphan shadow blocks separately), read/write sets and the keys that force scripts to run serially, warp-promotion candidates, and loop anti-patterns.

```text
xyo analyze <project.sb3> [--dot out.dot] [--top N] [--scripts N]
            [--type-flow] [--complexity]
```

## Options

| Option | Effect |
| --- | --- |
| `--dot FILE` (or `-o FILE`) | Write the conflict graph of worker-safe scripts as Graphviz DOT. |
| `--top N` | Number of conflict keys to display (default `20`). |
| `--scripts N` | Number of rows in the script table (`0` shows all scripts). |
| `--type-flow` | Append a CFG/type-set fixed-point report (per-script nodes, loop latches, known writes, barriers, and procedure-effect summaries). Type sets are conservative candidates, not a basis for removing runtime guards. |
| `--complexity` | Append a static Big-O complexity estimate for the project's loops. |

## Examples

```sh
# Basic structural report
xyo analyze project.sb3

# Export conflict graph and include complexity analysis
xyo analyze project.sb3 --dot conflicts.dot --complexity --scripts 0
```
