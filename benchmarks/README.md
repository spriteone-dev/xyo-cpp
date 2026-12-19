# Benchmarks

Upstream Scratch / TurboWarp comparison benchmarks for `xyo`.

## Structure

- `_shared/` — Shared utilities reused across all benchmarks:
  - `repos.mjs` — Shallow-clones and caches common upstream repositories (`TurboWarp/scratch-gui`, `scratchfoundation/scratch-blocks`, `TurboWarp/scratch-vm`, `scratchfoundation/scratch-vm`) into `benchmarks/.repos/` (gitignored).
  - `browser.mjs` — Zero-dependency Chrome DevTools Protocol (CDP) runner supporting both headless Chrome and headed browser mode.
  - `stats.mjs` — Summary statistics and Markdown formatting helpers.
- `clean-up/` — "Clean up Blocks" (きれいにする) benchmark comparing `xyo-fmt` (`packages/formatter`) against TurboWarp (`editor-devtools` Clean up Blocks+) and official Scratch (`cleanUp`).
- `scratchbench/` — Snapshot fetcher (`fetch.mjs`) for runtime scores from [ScratchBench](https://scratchbench.mistium.com/), written to `benchmarks/scratchbench/results.json` and `results.md`.

## Running Locally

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

## GitHub Actions

Trigger manually via **Actions → Benchmark (`workflow_dispatch`)** in `.github/workflows/benchmark.yml`.
