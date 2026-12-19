---
id: NATIVE-004
title: native backend の scratch-bench LLVM 差を縮める
status: in_progress
owner: agent-devin-0008828d
priority: P1
updated: 2026-12-19
---

## Scope

scratch-bench performance suite で LLVM backend が native backend を上回る
数学・リスト系 benchmark の差を縮める。第1段として mathop table、hot call
判定、xmm 割付、非 NaN 証明を対象にする。loop-carried phi の本格的な
register allocation は後続課題。

## Acceptance criteria

- [x] Validation posted

## Files / dependencies

- `packages/xyo-cpp/src/jit/native/lower_native_arith.cpp`
- `packages/xyo-cpp/src/jit/native/lower_native_internal.hpp`
- `packages/xyo-cpp/src/jit/native/lower_native_regalloc.cpp`
- `packages/xyo-cpp/src/jit/rt.cpp`
- `docs/notes/jit/native-math-table-regalloc-2026-12-19.md`
