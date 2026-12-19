---
title: xyo-optimizer
description: A standalone C++20 library and CLI for statically optimizing and minifying Scratch .sb3 projects.
template: splash
tableOfContents: false
hero:
  title: xyo-optimizer
  tagline: Statically optimize and minify Scratch projects, without running them.
  actions:
    - text: Getting Started
      link: /optimizer/getting-started/
      icon: right-arrow
  image:
    html: '<img src="/logos/optimizer.svg" width="512" height="512" alt="" />'
---

`xyo-optimizer` (`packages/optimizer`) is a standalone **C++20** library and CLI that rewrites `.sb3` files statically: it never runs the project, and it writes another `.sb3` file in its place.

It has **zero runtime and zero LLVM dependency** — no interpreter, no GC, no JIT. It depends only on [`xyo-mir`](/mir/), the standalone Scratch IR library, for parsing, lowering, and analysis. Everything this package does happens on the project data itself, before any player sees it.

Two kinds of operation:

- **Optimize** — rewrite scripts so they run faster in any player: promote yield-free loop procedures to warp mode, inline temporary variables and small non-recursive procedures, fold constant expressions, unroll small constant loops, and collapse linear recurrences into a guarded O(log N) matrix exponentiation. See [Passes](/optimizer/passes/).
- **Minify** — shrink the file losslessly: deflate-compress the archive, shorten block and comment IDs, and drop unreferenced assets and unreachable blocks. An `--aggressive` mode additionally prunes variables, lists, and broadcasts that nothing uses.

Because the output is a plain `.sb3` project, the result opens unchanged in Scratch, TurboWarp, and xyo. Nothing about the optimized file is specific to one player.

- [Getting Started](/optimizer/getting-started/) — build the standalone CLI and run your first optimize/minify.
- [Passes](/optimizer/passes/) — what each rewrite does, and when the CLI applies it.
- [API Reference](/optimizer/api/) — the C++20 headers, options, stats, and full CLI grammar.
