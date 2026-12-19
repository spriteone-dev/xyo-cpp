---
id: NATIVE-007
title: cmp.guarded fast pathの冗長NaN healを除去
status: review
owner: agent-devin-0008828d
priority: P1
updated: 2026-12-19
---

## Scope

`xyo.cmp.guarded` numeric fast path で、bits 側の plain-number 判定と対応づいている f64 影へ冗長な NaN heal を掛けない。correctness invariant をコメントで明示し、collatz を中心に性能と parity を検証する。

## Acceptance criteria

- [x] Validation posted

## Files / dependencies

- `packages/xyo-cpp/src/jit/native/lower_native_cmp.cpp`
- `docs/notes/jit/native-cmp-guard-heal-2026-12-19.md`
