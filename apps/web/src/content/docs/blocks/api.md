---
title: API Reference
description: Complete TypeScript, Astro, C++, C ABI, and CLI API reference for @xyo/render (packages/render).
---

`@xyo/render` exposes four layers: a `scratchblocks`-compatible TypeScript/WASM API, Astro components & geometry helpers, a native C++20 library + C ABI, and a CLI binary.

## Package Entry Points

| Export Path | Purpose |
| --- | --- |
| `@xyo/render` | Main `scratchblocks`-compatible API + `init()` + `renderSVGString()` + geometry helpers |
| `@xyo/render/geometry` | `blockPath()`, `translatePath()`, `BlockKind` (`scratchGeometry.ts` compatible) |
| `@xyo/render/locales/*.json` | 79 bundled BSD-3-Clause Scratch locale definitions from `scratch-l10n@4.0.46` (`ja.json`, `de.json`, `ko.json`, `ar.json`, …) |
| `@xyo/render/astro/ScratchBlocks.astro` | SSR component that renders `scratchblocks` text via C++/WASM |
| `@xyo/render/astro/ScratchBlock.astro` | Slot-based Astro block component (compatible with `apps/web`) |
| `@xyo/render/astro/ScratchScript.astro` | Slot-based Astro script container + optional `code` prop for WASM SSR |
| `@xyo/render/astro/ScratchBlock3D.astro` | Extruded 3D CSS slice block component |
| `@xyo/render/wasm` | Raw Emscripten ES6 module factory (`createXyoRenderModule`) |

---

## TypeScript / JavaScript API

### Initialization & Locales

#### `init(moduleOptions?)`

```ts
function init(moduleOptions?: Record<string, unknown>): Promise<XyoRenderBridge>
```

Loads `dist/xyo_render.wasm`, initializes the C++ engine, flushes any languages queued via `loadLanguages()`, and automatically hooks Canvas 2D `measureText` in browser environments. Must be awaited once before calling synchronous APIs (`parse`, `render`, `renderSVGString`, etc.).

#### `loadLanguages(languages)` & `allLanguages`

```ts
function loadLanguages(languages: Record<string, LanguageData>): void
const allLanguages: Record<string, LanguageData>
```

Registers one or more locale JSON objects (for example imported from `@xyo/render/locales/ja.json`). Safe to call either before or after `init()`. English (`allLanguages.en`) is always built in.

---

### Parsing, Stringifying, and Translation

#### `parse(code, options?)`

```ts
function parse(code: string, options?: {
  inline?: boolean        // default: false
  languages?: string[]    // default: ['en']
}): Document
```

Parses `scratchblocks` text syntax into a `Document` AST. Throws if an unknown language code is passed or if the deprecated `dialect` option is supplied.

#### `stringify(doc)`

```ts
function stringify(doc: Document | ASTNode): string
```

Converts a parsed `Document` or AST node back to canonical `scratchblocks` text syntax (preserving escapes, overrides, aliases, and diff markers).

#### `fromJSON(json)`

```ts
function fromJSON(json: string | Record<string, unknown>): Document
```

Reconstructs a `Document` AST from a JSON string or object produced by `doc.toJSON()`.

#### AST Classes

All upstream `scratchblocks` model classes are exported:

- `Document` — `{ scripts: Script[] }`, `.stringify()`, `.translate(lang)`, `.toJSON()`
- `Script` — `{ blocks: ASTNode[], isEmpty: boolean, isFinal: boolean }`, `.stringify()`, `.translate(lang)`
- `Block` — `{ info: BlockInfo, children: ASTNode[], comment: Comment | null, diff: string | null }` + shape flags (`isHat`, `hasPuzzle`, `isFinal`, `isCommand`, `isOutline`, `isReporter`, `isBoolean`, `isRing`, `hasScript`, `isElse`, `isEnd`), `.stringify()`, `.translate(lang)`
- `Input` — `{ shape, value, menu, isRound, isBoolean, isStack, isInset, isColor, hasArrow, isDarker, isSquare, hasLabel, label }`
- `Label` — `{ value, cls, isLabel: true }`
- `Icon` — `{ name, isArrow, isIcon: true }` (`greenFlag`, `stopSign`, `turnLeft`, `turnRight`, `loopArrow`, `addInput`, `delInput`, `list`)
- `Comment` — `{ label, hasBlock, isComment: true }`
- `Glow` — `{ child, shape, info, isGlow: true }`

---

### Rendering

#### `renderSVGString(codeOrDoc, options?)`

```ts
function renderSVGString(
  codeOrDoc: string | Document,
  options?: {
    style?: 'scratch3' | 'scratch3-high-contrast' | 'scratch2' | 'xyo' | 'astro' // default: 'scratch3'
    scale?: number         // default: 1
    inline?: boolean       // default: false
    includeStyle?: boolean // default: true
    languages?: string[]   // default: ['en'] (when codeOrDoc is a string)
  },
): { svg: string; width: number; height: number }
```

Renders directly to an SVG XML string in C++/WASM without needing a browser DOM. Ideal for Astro SSR, Node, Bun, and static site generation.

#### `newView(doc, options?)` & `DocumentView`

```ts
function newView(doc: Document, options?: RenderOptions): DocumentView
```

Mirrors upstream `scratchblocks.newView()` (default style: `'scratch2'`):

- `view.render(): SVGSVGElement` — parses the rendered SVG into a DOM `SVGSVGElement` and records `view.width` / `view.height`
- `view.exportSVGString(): string` — returns standalone SVG XML with embedded `<style>`
- `view.exportSVG(): string` — returns `data:image/svg+xml;utf8,...` data URI
- `view.toCanvas(cb, exportScale?)` — draws the rendered SVG onto an HTML `<canvas>`
- `view.exportPNG(cb, scale?)` — exports a PNG Blob URL / data URL

#### `render(doc, options?)`

```ts
function render(doc: Document, options?: RenderOptions): SVGSVGElement
```

Shorthand for `newView(doc, options).render()`, adding `scratchblocks-style-<style>` to the returned `<svg>`.

#### `renderMatching(selector?, options?)`

```ts
function renderMatching(
  selector?: string, // default: 'pre.blocks'
  options?: {
    style?: RenderStyle
    inline?: boolean
    languages?: string[]
    scale?: number
    read?: (el: Element, options) => string
    parse?: (code: string, options) => Document
    render?: (doc: Document, options) => SVGSVGElement
    replace?: (el: Element, svg: SVGSVGElement, doc: Document, options) => void
  },
): void
```

Finds all DOM elements matching `selector`, parses their text, renders them to SVG, and replaces their content inside a `.scratchblocks` wrapper. `read`, `replace`, `getStyleCss`, and `appendStyles` are also exported individually.

---

## Astro Compatibility API

### Geometry Helpers (`@xyo/render/geometry`)

```ts
type BlockKind = 'stack' | 'hat' | 'cap' | 'c' | 'reporter' | 'boolean' | 'field'

function blockPath(kind: BlockKind, width: number, height: number, headHeight?: number): string
function translatePath(path: string, dx: number, dy: number): string
```

Character-for-character compatible with `apps/web/src/components/scratchGeometry.ts`. Delegates to the C++/WASM core when `init()` has completed, with an identical synchronous fallback for zero-init client hydration.

### Astro Components

#### `<ScratchBlocks />`

| Prop | Type | Default | Description |
| --- | --- | --- | --- |
| `code` | `string` | *(required)* | `scratchblocks` text syntax |
| `style` | `'scratch3' \| 'scratch3-high-contrast' \| 'scratch2' \| 'xyo'` | `'scratch3'` | Rendering style |
| `languages` | `string[]` | `['en']` | Language lookup order (bundled locales auto-loaded during SSR) |
| `scale` | `number` | `1` | Output SVG scale factor |
| `inline` | `boolean` | `false` | Inline span wrapper and single-line parse mode |
| `a11y` | `string` | `undefined` | Accessible `aria-label` (`role="img"`) |
| `decorative` | `boolean` | `false` | Sets `aria-hidden="true"` |
| `class` | `string` | `undefined` | Additional CSS class names |

#### `<ScratchBlock />`, `<ScratchScript />`, `<ScratchBlock3D />`

Drop-in replacements for the existing `apps/web/src/components/` counterparts with identical props (`kind`, `label`, `a11y`, `decorative`, `class`, `slices`). `<ScratchScript />` also accepts an optional `code` prop (`style`, `languages`, `scale`, `inline`) to render `scratchblocks` syntax via C++/WASM at SSR time.

---

## Native C++20 API & C ABI

### C++ Header (`include/xyo_render/render.hpp`)

```cpp
#include "xyo_render/render.hpp"

xyo::render::loadLanguageJson("ja", jaJsonString);

xyo::render::RenderOptions opts;
opts.style = "scratch3"; // "scratch3" | "scratch3-high-contrast" | "scratch2" | "xyo"
opts.languages = {"en", "ja"};
opts.scale = 1.0;

auto res = xyo::render::renderCode("when flag clicked\nmove (10) steps", opts);
// res.svg, res.width, res.height

// Astro geometry helpers
std::string d = xyo::render::astroBlockPath("hat", 240.0, 60.0);
std::string moved = xyo::render::astroTranslatePath(d, 0.0, 52.0);
```

### C ABI (`include/xyo_render/c_api.h`)

All WASM exports are plain `extern "C"` functions:

- `xyo_render_set_measure_cb(xyo_measure_text_fn cb)`
- `xyo_render_load_language(const char* code, const char* json)` / `xyo_render_has_language` / `xyo_render_list_languages_json`
- `xyo_render_parse_json` / `xyo_render_stringify` / `xyo_render_translate` / `xyo_render_translate_json`
- `xyo_render_doc_json_stringify` / `xyo_render_doc_json_translate` / `xyo_render_doc_json_svg`
- `xyo_render_svg(code, style, langs_csv, scale, inline_mode, include_style)`
- `xyo_render_last_width()` / `xyo_render_last_height()` / `xyo_render_last_error()` / `xyo_render_style_css(style)`
- `xyo_astro_block_path(kind, width, height, head_height)` / `xyo_astro_translate_path(path, dx, dy)`
- `xyo_render_alloc(size)` / `xyo_render_free(ptr)`

### Native CLI (`xyo-render`)

```text
Usage: xyo-render [options] [file]
  --style <scratch3|scratch3-high-contrast|scratch2|xyo>
  --scale <number>
  --inline
  --no-style
  --lang <code> <locale.json>
  --translate <code>
  --json | --stringify
```
