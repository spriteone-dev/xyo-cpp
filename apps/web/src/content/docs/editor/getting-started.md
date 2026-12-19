---
title: Getting Started
description: Install dependencies, start the xyo-editor dev server, and run the test suites.
---

`xyo-editor` lives in `packages/editor` as a pnpm workspace containing two packages: `packages/editor` (`xyo-editor`) and `packages/vm` (`@hikkaku/vm`).

## Prerequisites

- **pnpm** (workspace package manager, `pnpm@12.x`)
- **Bun** (used to run the unit, conformance, and Playwright browser test suites)

## Install and run

From the repository root:

```sh
cd packages/editor
pnpm install
pnpm dev
```

This starts the Vite dev server for `xyo-editor`.

## Type-check and build

```sh
pnpm check   # svelte-check + tsc across @hikkaku/vm and xyo-editor
pnpm build   # builds @hikkaku/vm and bundles xyo-editor (dist/editor.js + dist/style.css)
```

To pack the `xyo-cpp` WASM backend assets for the editor:

```sh
pnpm --filter xyo-editor pack:xyo-cpp
```

## Running tests

```sh
pnpm test                # @hikkaku/vm test suite
pnpm --filter xyo-editor test:unit   # editor unit tests
pnpm test:browser        # build + browser conformance & plugin tests
pnpm test:paint          # Paper.js paint editor browser tests
pnpm test:visual         # visual conformance tests
```

For a faster paint-editor check, run the smoke subset:

```sh
pnpm --filter xyo-editor test:paint:smoke
```

## Formatting and linting

```sh
pnpm lint    # vp check
pnpm fmt     # vp check --fix
```
