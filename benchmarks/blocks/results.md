# Scratch Blocks Rendering Benchmark (`xyo-blocks` vs `scratchblocks`)

- **Date**: 2026-12-19T16:32:32.122Z
- **OS**: linux 7.3.8 (x64)
- **CPU**: AMD Ryzen AI 7 PRO 350 w/ Radeon 860M (16 cores)
- **Node**: v26.14.0
- **Style**: `scratch3`
- **Browser**: Google Chrome 158.0.8127.107 (headless)
- **Upstream ref**: scratchblocks/scratchblocks `7c197bfaa5` (v3.7.2)
- **Runs per workload**: 7 (median reported)

## Browser (Chrome — Full Parse + SVG Render)

| Workload | Scripts | Blocks | `xyo-blocks` (WASM SVG) | `xyo-blocks` (WASM DOM) | `scratchblocks` (DOM) | `scratchblocks` (SVG string) | `xyo` SVG vs `scratchblocks` SVG | `xyo` DOM vs `scratchblocks` DOM |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `small` | 8 | 133 | 2.30 ms | 5.70 ms | 3.00 ms | 3.00 ms | **1.30x** | **0.53x** |
| `medium` | 35 | 650 | 6.40 ms | 25.50 ms | 12.10 ms | 15.10 ms | **2.36x** | **0.47x** |
| `large` | 120 | 2484 | 27.40 ms | 98.80 ms | 44.80 ms | 53.50 ms | **1.95x** | **0.45x** |
| `xlarge` | 300 | 6420 | 74.90 ms | 246.7 ms | 113.7 ms | 138.9 ms | **1.85x** | **0.46x** |

## Headless (Node.js / Native CLI)

| Workload | Scripts | Blocks | `xyo-blocks` (WASM render) | `xyo-blocks` (CLI render) | `xyo-blocks` (WASM parse) | `scratchblocks` (Node parse) | Parse speedup |
|---|---:|---:|---:|---:|---:|---:|---:|
| `small` | 8 | 133 | 1.71 ms | 3.76 ms | 0.687 ms | 0.308 ms | **0.45x** |
| `medium` | 35 | 650 | 6.01 ms | 9.29 ms | 3.16 ms | 2.23 ms | **0.71x** |
| `large` | 120 | 2484 | 26.50 ms | 32.13 ms | 12.23 ms | 5.35 ms | **0.44x** |
| `xlarge` | 300 | 6420 | 70.13 ms | 86.39 ms | 38.63 ms | 16.01 ms | **0.41x** |

## Notes

- **Browser**: Both `xyo-blocks` (`@xyo/render` C++/WASM) and upstream `scratchblocks` run inside the same Chrome page with real Canvas 2D `measureText` text width measurement.
- `xyo-blocks` (WASM SVG) runs `renderSvg()` directly in C++/WASM to produce a complete standalone SVG XML string (zero DOM mutations). `xyo-blocks` (WASM DOM) additionally parses that SVG into a live `SVGSVGElement` via `DOMParser` + `document.importNode`, matching `scratchblocks.render()`.
- `scratchblocks` (DOM) runs `parse()` + `newView().render()`. `scratchblocks` (SVG string) additionally calls `exportSVGString()` to produce a standalone SVG XML string.
- **Headless**: `scratchblocks` SVG rendering requires a browser DOM, so Node.js headless compares parser speed (`parse()` vs `parseJson()` + `JSON.parse`) alongside `xyo-blocks` DOM-free SSR rendering (WASM and native C++20 `xyo-render` CLI).
- **Layout parity**: Exact SVG `width` × `height` match between `xyo-blocks` and `scratchblocks` across all workloads.
