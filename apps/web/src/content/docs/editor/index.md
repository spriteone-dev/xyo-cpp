---
title: xyo-editor
description: The next-generation Scratch editor — Svelte 5 UI, Blockly workspace, Paper.js paint editor, pluggable runtime backends, and plugin host.
template: splash
hero:
  title: xyo-editor
  tagline: A modern, embeddable Scratch editor with pluggable runtimes
  actions:
    - text: Getting Started
      link: /editor/getting-started/
      icon: right-arrow
    - text: Architecture
      link: /editor/architecture/
      variant: minimal
  image:
    html: '<img src="/logos/editor.svg" width="512" height="512" alt="" />'
---

`packages/editor` is the Scratch-compatible web editor for the xyo ecosystem. It combines a Svelte 5 interface, a Blockly block workspace, a Paper.js vector/bitmap paint editor, and a pluggable runtime layer that can run projects on `@hikkaku/vm`, TurboWarp, or [`xyo-cpp`](/vm/).

| Component | Package | What it does |
| --- | --- | --- |
| Editor & Player UI | `packages/editor/packages/editor` (`xyo-editor`) | Full Scratch editor and standalone player built with Svelte 5, Blockly, and Paper.js, usable as an app or an embeddable library. |
| VM core | `packages/editor/packages/vm` (`@hikkaku/vm`) | TypeScript Scratch VM and project model with conformance fixtures and renderer bridge contracts. |
| Runtime backends | `RuntimeBackendRegistry` | Switch between built-in runtime backends (including TurboWarp and `xyo-cpp` WASM) without changing the editor UI. |
| Plugin system | `PluginHost` | Register built-in or external plugins with custom tabs, header slots, themes, and notifications. |

## Start here

- [Getting Started](/editor/getting-started/) — install dependencies, run the dev server, and execute unit, paint, and browser conformance tests.
- [Architecture](/editor/architecture/) — workspace layout, block/paint editors, runtime backends, and plugin host.
- [Embedding API](/editor/api/) — mount `Editor` or `Player` into any web app with `renderEditor` and `renderPlayer`.

## The sibling packages

- [xyo+](/plus/) is the unified `xyo` CLI and desktop launcher.
- [xyo-cpp](/vm/) runs Scratch projects with an interpreter, LLVM JIT, and AOT compiler.
- [xyo-blocks](/blocks/) renders Scratch blocks.
- [xyo-mir](/mir/) turns Scratch scripts into an intermediate representation for analysis.
- [xyo-optimizer](/optimizer/) makes smaller and faster copies of Scratch projects.
- [xyo-fmt](/fmt/) formats Scratch workspaces.
