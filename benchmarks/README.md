# Benchmarks

Upstream Scratch / TurboWarp comparison benchmarks for `xyo`.

## Structure

- `_shared/` — Shared utilities reused across all benchmarks:
  - `repos.mjs` — Shallow-clones and caches common upstream repositories (`TurboWarp/scratch-gui`, `scratchfoundation/scratch-blocks`, `TurboWarp/scratch-vm`, `scratchfoundation/scratch-vm`, `scratchblocks/scratchblocks`) into `benchmarks/.repos/` (gitignored).
  - `browser.mjs` — Zero-dependency Chrome DevTools Protocol (CDP) runner supporting both headless Chrome and headed browser mode.
  - `stats.mjs` — Summary statistics and Markdown formatting helpers.
- `blocks/` — Scratch blocks parsing & SVG rendering benchmark comparing `xyo-blocks` (`packages/render`, C++20 / WASM) against upstream [`scratchblocks`](https://github.com/scratchblocks/scratchblocks) in Chrome and Node.js.
- `clean-up/` — "Clean up Blocks" (きれいにする) benchmark comparing `xyo-fmt` (`packages/formatter`) against TurboWarp (`editor-devtools` Clean up Blocks+) and official Scratch (`cleanUp`).
- `lint/` — Static analysis & metrics benchmark comparing `xyo-lint` (`packages/linter`, C++20) against upstream [`se2p/LitterBox`](https://github.com/se2p/LitterBox) (Java) across synthetic (50 / 500 / 5000 blocks) and real LitterBox fixtures.
- `scratchbench/` — Snapshot fetcher (`fetch.mjs`) for runtime scores from [ScratchBench](https://scratchbench.mistium.com/), written to `benchmarks/scratchbench/results.json` and `results.md`.

## Running Locally

### `clean-up` (`xyo-fmt` vs TurboWarp vs Scratch)

```bash
# 1. Build xyo-fmt
cmake -S packages/formatter -B packages/formatter/build -DCMAKE_BUILD_TYPE=Release
cmake --build packages/formatter/build -j

# 2. Run clean-up benchmark (both headless & Chrome browser)
node benchmarks/clean-up/run.mjs

# Options:
node benchmarks/clean-up/run.mjs --mode headless
node benchmarks/clean-up/run.mjs --mode browser
node benchmarks/clean-up/run.mjs --mode browser --headed
```

Outputs are written to `benchmarks/clean-up/results.json` and `benchmarks/clean-up/results.md`.

### `blocks` (`xyo-blocks` vs `scratchblocks`)

```bash
# 1. Build xyo-render native CLI (WASM bundle is prebuilt in packages/render/dist/)
cmake -S packages/render -B packages/render/build -DCMAKE_BUILD_TYPE=Release
cmake --build packages/render/build -j

# 2. Run blocks benchmark (both headless & Chrome browser)
node benchmarks/blocks/run.mjs

# Options:
node benchmarks/blocks/run.mjs --mode headless
node benchmarks/blocks/run.mjs --mode browser
node benchmarks/blocks/run.mjs --mode browser --headed
node benchmarks/blocks/run.mjs --style scratch2
```

Outputs are written to `benchmarks/blocks/results.json` and `benchmarks/blocks/results.md`.

### `lint` (`xyo-lint` vs LitterBox)

```bash
# 1. Build xyo-lint
cmake -S packages/linter -B packages/linter/build -DCMAKE_BUILD_TYPE=Release
cmake --build packages/linter/build -j

# 2. Run lint benchmark
node benchmarks/lint/run.mjs

# Options:
node benchmarks/lint/run.mjs --runs 10
node benchmarks/lint/run.mjs --litterbox-jar /path/to/LitterBox-full.jar
```

Outputs are written to `benchmarks/lint/results.json` and `benchmarks/lint/results.md`.

## GitHub Actions

Trigger manually via **Actions → Benchmark (`workflow_dispatch`)** in `.github/workflows/benchmark.yml`.
