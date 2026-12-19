---
title: xyo-mir
description: A standalone C++20 intermediate representation library for analyzing and transforming Scratch projects.
template: splash
tableOfContents: false
hero:
  title: xyo-mir
  tagline: A standalone C++20 intermediate representation library for analyzing and transforming Scratch projects.
  actions:
    - text: Getting Started
      link: /mir/getting-started/
      icon: right-arrow
  image:
    html: '<img src="/logos/analyzer.svg" width="512" height="512" alt="" />'
---

`xyo-mir` (`packages/xyo-mir`) is a standalone **C++20** library and CLI. It parses Scratch projects, lowers them to structured intermediate representations (IR), and optimizes and verifies that IR — with no dependency on a runtime, GC, or LLVM.

It provides two IRs:

- **High-level MIR v2** — a structured SSA IR (`xyo::mir::Module`, schema version 2) for analysis and transformation. Tools can trace both branches of an `if-else` block, follow where they rejoin, and compare what each script reads and writes.
- **Low-level Dialect IR** — an MLIR-style SSA IR (`xyo::mir::dialect`) with regions, block arguments, a verifier, and a standard optimization pipeline, for runtimes that lower Scratch to native code.

The parser, both IRs, and all optimization passes were extracted from `xyo-cpp` into this library. An external runtime such as `xyo-cpp` depends on it as `xyo::mir`; `xyo-mir` never depends back.

- [Getting Started](/mir/getting-started/) — build the CLI with CMake and inspect the sample counter project.
- [Architecture](/mir/architecture/) — the layered design, from JSON/ZIP foundations to the two IRs.
- [API Reference](/mir/api/) — every public header and CLI subcommand.
