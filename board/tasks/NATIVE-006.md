---
id: NATIVE-006
title: native backendのloop-carried phi/register allocationを改善
status: review
owner: agent-devin-0008828d
priority: P1
updated: 2026-12-19
---

## Scope

scratch-bench performance suite で残る native/LLVM 差のうち、loop-carried
f64 phi を含む write-through xmm 割付の cost model を改善する。memory slot
を常に更新しつつ xmm に読み取り専用 copy を置く現行構造では、use が
2〜3 回だけの値でも def/use 両側の reg-reg copy が乗り、store forwarding
済みの memory 経由より遅い。use 4 回未満の SSA 値は xmm 割付対象から
外す。callee-saved pin 自体の cost model は次段で扱う。

## Acceptance criteria

- [x] Validation posted

## Files / dependencies

- `packages/xyo-cpp/src/jit/native/lower_native_regalloc.cpp`
- `docs/notes/jit/native-xmm-write-through-threshold-2026-12-19.md`
