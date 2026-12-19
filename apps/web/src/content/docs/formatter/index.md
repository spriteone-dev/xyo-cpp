---
title: xyo-formatter (xyo-fmt)
description: A blazing-fast C++20 Scratch .sb3 formatter compatible with TurboWarp Clean up Blocks+.
template: splash
hero:
  title: xyo-fmt
  tagline: Blazing-fast TurboWarp Clean up Blocks+ compatible formatter for Scratch .sb3 projects.
  actions:
    - text: Getting Started
      link: /formatter/getting-started/
      icon: right-arrow
  image:
    html: '<img src="/logos/formatter.svg" width="512" height="512" alt="" />'
---

`xyo-fmt` (`packages/formatter`) is a standalone **C++20** library and CLI that formats Scratch `.sb3` and `project.json` workspaces at native speed, compatible with TurboWarp's **Clean up Blocks +** (`きれいにする+`).

It has **zero runtime and zero LLVM dependency** — depending only on [`xyo-mir`](/mir/) for JSON and ZIP handling, compiled with `-fno-exceptions -fno-rtti`.

## Key Features

- **TurboWarp Clean up Blocks+ layout (`--mode columns`)**: Automatically groups scripts into columns based on horizontal overlap, preserves vertical order within each column, and snaps positions to the Scratch workspace grid (`40px` by default).
- **Attached comment tracking**: Moves block-attached comments by the exact `(dx, dy)` delta of their parent script so comment wires never stretch across the workspace.
- **Additional layout modes**: `--mode single` (classic Scratch single-column clean up) and `--mode category` (group columns by hat type: green flag, events, clones, custom blocks, orphans).
- **Optional cleanup**: `--delete-orphans` removes unattached top-level non-hat stacks; `--delete-unused-procs` prunes uncalled custom block definitions. Both are off by default so formatting is lossless.
- **CI-ready `--check` mode**: Exits `0` if already formatted, `1` if changes are needed.

See [Getting Started](/formatter/getting-started/) for build instructions, CLI usage, and an interactive layout preview.

For shrinking project file size or optimizing scripts, see [xyo-optimizer](/optimizer/).
