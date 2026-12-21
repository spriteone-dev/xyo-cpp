---
id: SAIKYO-004
title: saikyo-fp事前証明済みrewriteカタログ拡充
status: in_progress
owner: devin-kicky
priority: P1
updated: 2026-12-21
---

## Scope

`packages/saikyo-fp` に探索を伴わない事前証明済み rewrite カタログを追加する。代数的な因数分解・定数畳み込み・相殺・累乗再構成に加え、整数合同条件付きの丸め規則を schema として保持し、適用時は解析済み出力ドメインで side condition を検査する。適用結果は元式から最終式への certificate request として返す。xyo JIT 本体への自動適用は対象外。

## Acceptance criteria

- [x] 500件以上の証明済み schema が catalog validation test を通る
- [x] side condition を満たさない符号付き零・丸め残差ケースを拒否する
- [x] `expr catalog` CLI が改善・未改善・JSON出力を返す
- [x] saikyo-fp ctest と xyo-native-wasm-smoke build が通る
- [x] Validation posted

## Files / dependencies

`packages/saikyo-fp/include/catalog.hpp`, `include/saikyo_api.hpp`, `tools/saikyo-fp/{cli.cpp,cli.hpp,commands_expr.cpp}`, `tests/catalog_test.cpp`, `tests/cli_smoke.cmake`, `CMakeLists.txt`, `README.md`, `docs/cli.md`, `AGENTS.md`
