---
id: NATIVE-009
title: Windows x64 native JIT backend の ABI 対応と最適化
status: in_progress
owner: agent-devin-windows
priority: P1
updated: 2026-12-20
---

## Scope

Windows x64 (MinGW/UCRT) で LLVM 非依存 native JIT backend を正しく実行し、
SysV 前提の生成コードと Windows x64 ABI の境界を整備する。既定 backend への
昇格可否を性能と parity で評価する。

## Acceptance criteria

- [ ] Validation posted

## Files / dependencies

- `packages/xyo-cpp/src/jit/native/*`
- `packages/xyo-cpp/CMakeLists.txt`
- `packages/xyo-cpp/tests/unit/test_lower_native.cpp`
- `docs/notes/jit/`
