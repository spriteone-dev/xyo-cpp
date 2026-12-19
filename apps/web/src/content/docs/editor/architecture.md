---
title: Architecture
description: Workspace structure, editor subsystems, pluggable runtime backends, and plugin host in xyo-editor.
---

## Workspace layout

`packages/editor` is a self-contained pnpm workspace inside `xyo-cpp`:

```text
packages/editor/
├── packages/
│   ├── editor/          # `xyo-editor` — Svelte 5 editor & player app + library
│   │   ├── src/
│   │   │   ├── Editor.svelte      # Full editor UI (blocks, costumes, sounds, stage)
│   │   │   ├── Player.svelte      # Standalone project player
│   │   │   ├── editor.ts          # Public library entry point
│   │   │   ├── components/        # Reusable UI components
│   │   │   ├── features/          # Feature modules (paint, sound, etc.)
│   │   │   └── lib/               # Blockly adapter, runtime backends, plugin host
│   │   └── test/                  # Unit, paint, and Playwright browser tests
│   └── vm/              # `@hikkaku/vm` — TypeScript Scratch VM & conformance tests
├── pnpm-workspace.yaml
└── package.json
```

## Core subsystems

### Block workspace (Blockly)

`src/lib/blockly-adapter.ts` and `src/lib/block-input-specs.ts` bridge Scratch's `.sb3` block JSON with Blockly 12, handling Scratch-compatible block definitions, Japanese/English translations, flyout layout, and live synchronization with the active runtime VM.

### Paint editor (Paper.js)

The costume editor uses Paper.js for vector and bitmap editing, with scoped asset history (`src/lib/asset-history-scope.ts`, `src/lib/paint-history.ts`), SVG sanitization via DOMPurify, and a dedicated browser test suite (`test:paint`) verifying zoom, viewport clamping, and tool parity with `scratch-paint`.

### Pluggable runtime backends

Instead of hard-coding a single VM, `xyo-editor` routes project execution through `RuntimeBackendRegistry` (`src/lib/runtime-backends.ts`):

- **`@hikkaku/vm`** — built-in TypeScript VM running in a Web Worker (`src/lib/runtime.worker.ts`).
- **TurboWarp** — `src/lib/register-turbowarp.ts` and `src/lib/turbowarp-backend.ts` provide in-place block syncing and visual report bubbles.
- **`xyo-cpp`** — `src/lib/register-xyo.ts` and `src/lib/xyo-cpp-backend.ts` connect the editor to the WebAssembly build of [`xyo-cpp`](/vm/).

### Plugin host

`PluginHost` (`src/lib/plugins/`) manages built-in and external plugins. Plugins can register custom editor tabs, header slots, themes, and notifications, and persist state through `PluginStorage`.
