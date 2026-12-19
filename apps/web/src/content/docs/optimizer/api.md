---
title: API Reference
description: C++20 public headers, options, and CLI reference for the standalone xyo-optimizer library (packages/optimizer).
---

`xyo-optimizer` is a C++20 static library (CMake targets `xyo_optimizer` / `xyo::optimizer`) plus a standalone CLI (`xyo-optimizer`). All public headers live under `packages/optimizer/include/xyo_optimizer/` and are included as `"xyo_optimizer/<name>.hpp"`. The single namespace is `xyo::optimizer`. The library depends only on `xyo-mir` (`xyo::mir`); it has no runtime, GC, or LLVM dependency.

## Linking

```cmake
add_subdirectory(path/to/packages/optimizer)
target_link_libraries(my_app PRIVATE xyo::optimizer)
```

CMake options (all in `packages/optimizer/CMakeLists.txt`):

| Option | Default | Meaning |
| --- | --- | --- |
| `XYO_OPTIMIZER_BUILD_CLI` | `ON` | Build the `xyo-optimizer` CLI executable |
| `XYO_OPTIMIZER_BUILD_TESTS` | `ON` | Build the optimizer unit tests and register them with CTest |

The only external dependencies are `xyo::mir` and zlib (`ZLIB::ZLIB`); under Emscripten zlib comes from `-sUSE_ZLIB=1` via `xyo-mir`.

```cpp
#include "xyo_optimizer/sb3_minify.hpp"
#include "xyo_optimizer/sb3_rewrite.hpp"

xyo::optimizer::Sb3RewriteResult r =
    xyo::optimizer::rewriteSb3File("project.sb3", "project.opt.sb3",
                                   xyo::optimizer::defaultOptimizeOptions());
if (!r.ok) {
    // r.error describes the failure
} else {
    // r.data holds the output .sb3 bytes (also written to the output path)
    // r.stats.procsWarped, r.stats.loopsUnrolled, ...
}
```

## Rewrite / optimize — `xyo_optimizer/sb3_rewrite.hpp`

### Options: `Sb3RewriteOptions`

| Field | Type | Default | Meaning |
| --- | --- | --- | --- |
| `warp` | `bool` | `true` | Promote yield-free loop procedures to warp mode |
| `warpMinBlocks` | `size_t` | `40` | Minimum procedure size (blocks) for warp promotion |
| `inlineTemps` | `bool` | `true` | Inline single-write/single-read temporary variables into the following condition |
| `inlineProcedures` | `bool` | `false` | Inline non-recursive procedure calls at the call site |
| `unrollLoops` | `bool` | `false` | Unroll constant-count `control_repeat` loops |
| `foldConstants` | `bool` | `false` | Statically fold literal-only operator expressions |
| `optimizeRecurrences` | `bool` | `false` | Rewrite affine recurrence loops as guarded O(log N) matrix exponentiation |
| `unrollLimit` | `size_t` | `64` | Maximum constant iteration count eligible for unrolling |
| `unrollBodyLimit` | `size_t` | `64` | Maximum body size (blocks) eligible for unrolling |
| `unrollNonWarp` | `bool` | `false` | Also unroll loops outside warp contexts |
| `inlineLimitBlocks` | `size_t` | `64` | Maximum procedure body size (blocks) eligible for inlining |
| `maxBlocks` | `size_t` | `30000` | Maximum blocks per target after rewriting (expansion guard) |
| `minify` | `bool` | `false` | Run minify after rewriting |
| `minifyAggressive` | `bool` | `false` | Minify aggressively (also prune unused variables/lists/broadcasts) |

`defaultOptimizeOptions()` returns the `xyo optimize` preset: `warp = true` with `warpMinBlocks = 2`, `inlineTemps`, `inlineProcedures`, `unrollLoops`, `foldConstants`, and `optimizeRecurrences` all on, and `minify = true` (non-aggressive). A default-constructed `Sb3RewriteOptions{}` is the conservative `rewrite` preset: warp promotion (≥ 40 blocks) plus temporary inlining only.

### Stats: `Sb3RewriteStats`

Counters describing what a rewrite did: `procsScanned`, `procsWarped`, `procsInlined`, `loopsUnrolled`, `foldOps`, `recurrencesOptimized`, `tempsInlined`; sizes `blocksBefore`/`blocksAfter`, `projectJsonIn`/`projectJsonOut`, `outputBytes`; and `log`, a list of human-readable per-rewrite notes (printed by the CLI with `--report`).

### Result and functions

- `Sb3RewriteResult` — `bool ok`, `std::string error`, `std::vector<uint8_t> data` (the output `.sb3` bytes; empty on failure), `Sb3RewriteStats stats`.
- `rewriteSb3(const uint8_t* data, size_t size, const Sb3RewriteOptions& options = {})` → `Sb3RewriteResult` — rewrite an in-memory `.sb3`.
- `rewriteSb3File(const char* inPath, const char* outPath, const Sb3RewriteOptions& options = {})` → `Sb3RewriteResult` — read a file (UTF-8 paths), rewrite it, and write the result to `outPath`.
- `defaultOptimizeOptions()` → `Sb3RewriteOptions` — the full-preset options described above (inline, in the header).

## Minify — `xyo_optimizer/sb3_minify.hpp`

### Options: `Sb3MinifyOptions`

| Field | Type | Default | Meaning |
| --- | --- | --- | --- |
| `compress` | `bool` | `true` | Deflate-compress ZIP entries (disabled at `level == 0`) |
| `level` | `int` | `9` | zlib compression level, 0–9 (0 = store) |
| `compactIds` | `bool` | `true` | Reassign block/comment IDs to short IDs |
| `dropUnusedAssets` | `bool` | `true` | Drop ZIP assets not referenced by `project.json` |
| `dropOrphanBlocks` | `bool` | `true` | Drop blocks unreachable from any top-level stack, plus their comments |
| `dropUnusedVariables` | `bool` | `false` | Drop unused variables/lists/broadcasts (lossy; the `--aggressive` step) |
| `stripComments` | `bool` | `false` | Drop all project comments (lossy) |

### Stats: `Sb3MinifyStats`

Sizes: `inputBytes`/`outputBytes`, `projectJsonIn`/`projectJsonOut`. Counts: `blocksBefore`/`blocksAfter`, `commentsBefore`/`commentsAfter`, `variablesBefore`/`variablesAfter` (variables + lists + broadcasts), `assetsBefore`/`assetsAfter` (ZIP entries other than `project.json`), `assetsDropped`, `assetsDeduped`, and `zipCompressed`/`zipStored`.

### Result and functions

- `Sb3MinifyResult` — `bool ok`, `std::string error`, `std::vector<uint8_t> data`, `Sb3MinifyStats stats`.
- `minifySb3(const uint8_t* data, size_t size, const Sb3MinifyOptions& options = {})` → `Sb3MinifyResult`.
- `minifySb3File(const char* inPath, const char* outPath, const Sb3MinifyOptions& options = {})` → `Sb3MinifyResult` (UTF-8 paths).

## CLI

```text
xyo-optimizer <COMMAND>

Commands:
  optimize  Apply every optimization pass, then minify.
  rewrite   Apply the conservative mechanical rewrites only.
  minify    Shrink the .sb3 without changing any script.
  help      Print this message or the help of the given subcommand(s)
```

Common form: `xyo-optimizer <COMMAND> <INPUT> [-o|--output <PATH>] [flags]`. Without `-o`, `optimize`/`rewrite` write `<name>.opt.sb3` and `minify` writes `<name>.min.sb3` next to the input. On success each command prints a short report to stdout (`--report` adds the per-rewrite log to stderr); failures print `optimize failed: …` / `rewrite failed: …` / `minify failed: …` to stderr. Exit codes: `0` success, `1` runtime error, `2` usage error.

### `xyo-optimizer optimize`

Starts from `defaultOptimizeOptions()` (all passes on, `warpMinBlocks = 2`, minify on), then applies flags:

| Flag | Effect |
| --- | --- |
| `--report` | Print the per-pass rewrite log to stderr |
| `--aggressive` | Also prune unused variables/lists/broadcasts during minify |
| `--no-minify` | Skip the trailing minify step |
| `--no-warp` | Disable warp promotion |
| `--no-inline-temps` | Disable temporary-variable inlining |
| `--no-inline-procs` | Disable procedure inlining |
| `--no-unroll` | Disable constant loop unrolling |
| `--no-fold` | Disable constant folding |
| `--no-recurrence` | Disable the linear-recurrence rewrite |
| `--unroll-non-warp` | Also unroll loops outside warp contexts |
| `--warp-min N` | Minimum procedure size for warp promotion |
| `--unroll-limit N` | Maximum constant iteration count for unrolling (default 64) |
| `--unroll-body-limit N` | Maximum loop body size for unrolling (default 64) |
| `--inline-limit N` | Maximum procedure body size for inlining (default 64) |
| `--max-blocks N` | Maximum blocks per target after rewriting (default 30000) |

### `xyo-optimizer rewrite`

Starts from the conservative defaults (`warpMinBlocks = 40`, no inlining/unrolling/folding/minify):

| Flag | Effect |
| --- | --- |
| `--report` | Print the per-pass rewrite log to stderr |
| `--no-warp` | Disable warp promotion |
| `--no-inline-temps` | Disable temporary-variable inlining |
| `--warp-min N` | Minimum procedure size for warp promotion (default 40) |
| `--minify` | Run minify after rewriting |
| `--aggressive` | Run minify and prune unused variables/lists/broadcasts |

### `xyo-optimizer minify`

| Flag | Effect |
| --- | --- |
| `--level N` | ZIP compression level 0–9 (default 9) |
| `--store` | Disable compression (equivalent to `--level 0`) |
| `--keep-ids` | Preserve block and comment IDs |
| `--keep-assets` | Keep assets not referenced by `project.json` |
| `--keep-orphans` | Keep blocks unreachable from any top-level stack |
| `--strip-comments` | Remove all project comments (lossy) |
| `--aggressive` | Remove unused variables, lists, and broadcasts (lossy) |

See [Passes](/optimizer/passes/) for what each rewrite does and the reasoning behind its guardrails.
