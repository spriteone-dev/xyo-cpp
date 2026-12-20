---
id: MACOS-001
title: GitHub Actionsを使ったmacOS実行性能の最適化
status: in_progress
owner: devin-4118081e
priority: P1
updated: 2026-12-20
---

## Scope

GitHub Actions macOS runner 上で scratch-bench を interleaved rounds で測り、macOS の実行性能へ効果がある変更だけを採用する。対象は数値文字列 parsing、Release 向け LTO/target CPU、LLVM machine codegen tier。

## Acceptance criteria

- [ ] macOS runner の baseline/candidate 比較結果を artifact/summary に残す
- [ ] checksum mismatch がない
- [ ] 効果が確認できた変更だけを PR に含める
- [ ] Validation posted

## Files / dependencies

- `.github/workflows/macos-perf.yml`
- `.github/workflows/macos-number-parse.yml`
- `docs/platform/macos.md`
- `docs/notes/perf/macos-actions-perf-2026-12-20.md`
- `packages/xyo-cpp/CMakeLists.txt`
- `packages/xyo-cpp/src/core/jsnum.cpp`
- `packages/xyo-cpp/src/jit/backend_llvm.cpp`
- `packages/xyo-cpp/src/jit/llvm_compat.hpp`
- `packages/xyo-cpp/tests/unit/test_scratch_compat.cpp`
- `packages/xyo-cpp/third_party/fast_float/`
- `packages/xyo-cpp/tools/bench_number_parse.cpp`
- `packages/xyo-cpp/tools/scratchbench-rounds.ts`
