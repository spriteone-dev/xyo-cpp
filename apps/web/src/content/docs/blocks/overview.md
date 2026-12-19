---
title: Architecture Overview
description: How @xyo/render (packages/render) parses scratchblocks syntax in C++20 and renders SVG natively or via WebAssembly.
---

`@xyo/render` (`packages/render`) implements the full `scratchblocks` parsing, translation, and SVG layout pipeline in standalone **C++20** with zero external runtime dependencies, targeting both native C++ binaries and WebAssembly (`wasm32-emscripten`).

## Processing Pipeline

```
scratchblocks text
  │
  ▼
LineParser (src/cpp/parser.cpp)
  ├── UTF-8 codepoint decoder & HTML entity decode (&lt; / &gt;)
  ├── Input / reporter / boolean / embedded script ({ ... }) / icon / :: override / // comment lexing
  └── Comparison operator disambiguation inside < ... >
  │
  ▼
Registry & Block Resolution (src/cpp/blocks.cpp)
  ├── 233 built-in Scratch 2 / Scratch 3 / extension definitions (generated_commands.hpp)
  ├── Dynamic locale loader (79 bundled BSD-3-Clause locales + English) with minifyHash() & Unicode icon fallback
  ├── 9 collision disambiguation rules + CONTROL_STOP cap/stack special case
  └── Custom procedure define-hat (prefix/suffix), custom-arg, and list auto-recognition
  │
  ▼
AST Document (src/cpp/ast.hpp)
  ├── Document → Script → Block / Glow / Comment → Label / Icon / Input / Block / Script
  ├── stringify() (canonical round-trip escaping, aliases, diff markers, translated `end`)
  ├── translate(lang) (reorders %1/%2 arguments, CONTROL_ELSE insertion, definePrefix/Suffix)
  └── JSON serialization / deserialization (zero-dependency src/cpp/json.hpp)
  │
  ▼
SVG Renderers
  ├── scratch3 & scratch3-high-contrast (src/cpp/render_scratch3.cpp)
  ├── scratch2 (src/cpp/render_scratch2.cpp)
  └── xyo monochrome outline + Astro geometry (src/cpp/render_xyo.cpp)
```

## C++20 Core & WebAssembly Bridge

### Zero External Dependencies

The C++ library compiles cleanly with standard C++20 (`g++`, `clang++`, and `em++`):

- **UTF-8 utilities** (`src/cpp/utf8.hpp`) handle decoding, trimming, and multi-script Unicode lowercasing (Latin, German umlauts/`ß`, Greek, Cyrillic, Armenian, full-width) needed by `minifyHash()`.
- **JSON engine** (`src/cpp/json.hpp`) parses upstream locale JSON files dynamically at runtime and serializes/deserializes the AST across the WASM boundary without adding third-party headers.
- **Asset generation** (`scripts/generate-data.mjs`) extracts upstream command specs, Scratch 2 SVG bevel/dark filters, Scratch 3 original & high-contrast icon `<defs>`, and CSS rules into `generated_commands.hpp` and `generated_assets.hpp`.

### Heap-Allocated WASM String Marshalling

The TypeScript bridge (`src/ts/wasm.ts`) allocates UTF-8 input buffers on the WASM linear heap via `_xyo_render_alloc` / `_xyo_render_free` (paired with a 1 MB WASM stack) instead of passing large payloads through Emscripten's stack-allocated `ccall` string helper. This ensures loading all bundled locale JSON files or rendering huge stress-test documents never hits stack overflow limits.

### Text Measurement Strategy

Accurate block sizing depends on text width measurement:

- **Browser**: `init()` automatically detects `document.createElement('canvas')` and registers a cached Canvas 2D `measureText` callback via `xyo_render_set_measure_cb`, matching upstream browser `scratchblocks` widths pixel-for-pixel.
- **SSR / Node / Bun / Native CLI**: When no DOM Canvas is present, the C++ core falls back to a built-in proportional glyph width table (`src/cpp/text_metrics.hpp`) calibrated for Helvetica Neue / Arial / Geist with full-width CJK and font-weight adjustments.

## Built-in Rendering Styles

| Style | CSS Class Prefix | Characteristics |
| --- | --- | --- |
| `scratch3` | `.sb3-*` | Scratch 3.0 flat geometry, 40×40 extension icons with vertical dividers, cat hats with ears/face, RTL flipping, inline `<style>` & icon `<defs>` |
| `scratch3-high-contrast` | `.sb3-*` + `.scratchblocks-style-scratch3-high-contrast` | High-contrast palette with dark labels and dedicated high-contrast icon variants |
| `scratch2` | `.sb-*` | Classic Scratch 2.0 beveled blocks with SVG `<filter>` definitions (`bevelFilter`, `inputBevelFilter`, `inputDarkFilter`), `even-odd` ring cutouts, and `procHatCap` |
| `xyo` (alias: `astro`) | `.xyo-sb-*` | Monochrome geometric outline style matching `apps/web`: single stroked `<path>` union per script, `currentColor` / CSS custom properties for light & dark themes, no filled backgrounds |

## Astro Monochrome Renderer Compatibility

The existing site components (`apps/web/src/components/ScratchBlock.astro`, `ScratchScript.astro`, `ScratchBlock3D.astro`, `scratchGeometry.ts`) draw monochrome outlines measured from live HTML typography. `@xyo/render` preserves 100% compatibility:

1. **Exact Geometry Parity**: `astroBlockPath()` and `astroTranslatePath()` in `src/cpp/render_xyo.cpp` reproduce `apps/web/src/components/scratchGeometry.ts` character-for-character across all 7 block kinds (`stack`, `hat`, `cap`, `c`, `reporter`, `boolean`, `field`), tiny-container fallbacks, and path translations.
2. **Drop-in Astro Components**: `packages/render/astro/` provides compatible `ScratchBlock.astro`, `ScratchScript.astro`, and `ScratchBlock3D.astro` components, plus `ScratchBlocks.astro` for direct `scratchblocks` syntax SSR rendering.
3. **Zero-JS Fallback & Theme Tracking**: `xyo` SVG output uses `var(--sb-stroke, currentColor)` and `var(--sl-color-white, currentColor)` so rendered scripts automatically adapt to light mode, dark mode, and print stylesheets.

## Parity & Verification

`@xyo/render` is verified against upstream `scratchblocks` (`3.7.2`) and `apps/web`:

- **Upstream syntax test suite**: All test groups from `scratchblocks/tests/syntax.test.js` (symbols, literals, escaping, overrides, color literals, list recognition, all 9 disambiguations across `en`/`de`/`ja`, standalone blocks, C-blocks & comments, `<`/`>` operators, renamed Scratch 2/3 blocks, multi-language `translate()`, `define` hats across `en`/`de`/`pt_br`/`rap`/`uz`, and `+/-` diffs) pass against the compiled WASM module (`105 pass / 0 fail`, 890 assertions).
- **Differential fixture parity**: With bundled locales loaded, all 11 upstream `.txt` test fixtures (541 scripts including `all-blocks.txt`, `all-blocks-de.txt`, `extensions.txt`, `languages.txt`, `snap-hacks.txt`, and `stress-test.txt`) produce 100% character-identical `stringify()` output compared to upstream `scratchblocks` and render cleanly across all 4 styles.
- **Astro geometry parity**: Exhaustive cross-checks against `apps/web/src/components/scratchGeometry.ts` verify exact string equality for all kinds, sizes, edge cases (`NaN`, negative/tiny dimensions), and `translatePath()` offsets.

## Licensing & Provenance

`@xyo/render` is strictly permissively licensed (MIT + BSD-3-Clause) with no AGPL assets:

- **Original code & `xyo` / Face Sensing icons**: MIT (`LICENSE`).
- **Syntax specs, command tables, aliases, and CSS**: Derived from `scratchblocks/scratchblocks` (MIT).
- **Bundled locales (`packages/render/locales/*.json`)**: Extracted exclusively from `scratch-l10n@4.0.46` (**BSD-3-Clause**, the final release prior to `scratch-l10n`'s v5.0.0 AGPL-3.0 relicensing) via `scripts/build-locales.mjs`.
- **Scratch 3 block/extension icons**: Pre-AGPL BSD-3-Clause releases; post-2024 additions such as Face Sensing use original MIT geometric SVGs. Full attributions live in `packages/render/THIRD_PARTY_LICENSE`.
