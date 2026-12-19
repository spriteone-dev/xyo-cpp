# `@xyo/render`

C++20 / WebAssembly Scratch blocks parser and SVG renderer with:

- **Full [`scratchblocks/scratchblocks`](https://github.com/scratchblocks/scratchblocks) compatibility**:
  - Complete syntax parser, AST (`Label`, `Icon`, `Input`, `Block`, `Comment`, `Glow`, `Script`, `Document`), `stringify()`, multi-language `translate()`, `parse()`, `newView()`, `render()`, `renderMatching()`, `fromJSON()`, `loadLanguages()`, `allLanguages`
  - All 233 Scratch 2 / Scratch 3 / extension command definitions and 79 bundled BSD-3-Clause locale JSON files (`locales/*.json`, extracted from `scratch-l10n@4.0.46`, plus built-in English = 80 languages total; see `THIRD_PARTY_LICENSE`)
  - All upstream rendering styles: `scratch3`, `scratch3-high-contrast`, and `scratch2` (including cat hats, extension icons, SVG bevel/dark filters, rings, comments, diffs, and RTL layout)
- **Existing Astro monochrome renderer compatibility**:
  - Character-for-character compatible `blockPath` / `translatePath` geometry (`src/ts/geometry.ts`, backed by C++/WASM)
  - Built-in `xyo` monochrome geometric outline SVG style matching `apps/web/src/components/ScratchBlock.astro` & `ScratchScript.astro`
  - Drop-in Astro components (`astro/ScratchBlock.astro`, `astro/ScratchScript.astro`, `astro/ScratchBlock3D.astro`, `astro/ScratchBlocks.astro`)

## Build & Test

```bash
# Native C++20 library, CLI (xyo-render), and unit tests
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# WebAssembly (Emscripten) -> dist/xyo_render.mjs + dist/xyo_render.wasm
bash scripts/build-wasm.sh

# TypeScript / WASM test suite (including upstream scratchblocks syntax tests & Astro compat)
bun test tests/ts
```

## Usage

### TypeScript / JavaScript (`scratchblocks` API)

```ts
import scratchblocks, { init, loadLanguages, renderSVGString } from '@xyo/render'
import ja from '@xyo/render/locales/ja.json'

loadLanguages({ ja })
await init()

const doc = scratchblocks.parse(`when flag clicked
repeat (10)
  move (10) steps
end`)

const { svg, width, height } = renderSVGString(doc, { style: 'scratch3', scale: 1 })
```

### Astro Components

```astro
---
import ScratchBlocks from '@xyo/render/astro/ScratchBlocks.astro'
import ScratchScript from '@xyo/render/astro/ScratchScript.astro'
import ScratchBlock from '@xyo/render/astro/ScratchBlock.astro'
---

<!-- Render scratchblocks syntax directly at SSR time via C++/WASM -->
<ScratchBlocks style="xyo" code={`
when flag clicked
repeat (10)
  change [counter v] by (1)
end
`} />

<!-- Or use existing slot-based Astro components (100% compatible) -->
<ScratchScript a11y="Repeat 10 times">
  <ScratchBlock kind="hat" label="when flag clicked" />
  <ScratchBlock kind="c">
    repeat <ScratchBlock kind="field" label="10" />
    <ScratchScript slot="body">
      <ScratchBlock>move <ScratchBlock kind="field" label="10" /> steps</ScratchBlock>
    </ScratchScript>
  </ScratchBlock>
</ScratchScript>
```
