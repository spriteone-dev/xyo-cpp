---
id: MACOS-002
title: JIT_BACKEND=nativeのmacOS実行最適化
status: in_progress
owner: devin-4118081e
priority: P1
updated: 2026-12-20
---

## Scope

`XYO_JIT_BACKEND=native`（x86-64/System V）を対象に、GitHub Actions
`macos-15`（arm64）と `macos-15-intel`（x86_64）で scratch-bench を計測し、correctness を保ったまま
macOS 実行性能を改善する。LLVM backend は対象外。

## Acceptance criteria

- [ ] native backend が scratch-bench performance 47/47 を checksum 一致で完了
- [ ] macOS arm64/x86_64 runner で base/head interleaved rounds の比較 artifact を取得
- [ ] 効果と correctness を確認した変更だけ PR 化

## Files / dependencies

- `.github/workflows/macos-native-perf.yml`
- `packages/xyo-cpp/src/jit/native/lower_native_control.cpp`
- `packages/xyo-cpp/src/jit/native/lower_native_list_hoist.hpp`
- `packages/xyo-cpp/src/jit/native/lower_native_regalloc.cpp`
- `packages/xyo-cpp/src/jit/native/a64_emit.cpp`
- `packages/saikyo-fp/include/engine.hpp`
- `packages/xyo-cpp/CMakeLists.txt`
- `docs/notes/jit/native-phi-residency-investigation-2026-12-20.md`
- `docs/notes/jit/native-a64-emitter-instruction-count-2026-12-20.md`
- NATIVE-008 と resident phi 周りでファイルが重なる
