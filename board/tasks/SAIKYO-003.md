---
id: SAIKYO-003
title: saikyo-fp自動探索スーパーオプティマイザ
status: review
owner: devin-kicky
priority: P1
updated: 2026-12-21
---

## Scope

`packages/saikyo-fp` に整数ドメイン向けの列挙型スーパーオプティマイザを追加する。式 DAG を共有後コスト順に自動列挙し、binary64 fingerprint で候補を絞り、採用候補は reduced-product 証明で検証する。CLI・host API・テスト・ドキュメントを整備する。xyo JIT 本体への自動適用はこのタスクの範囲外。

## Acceptance criteria

- [x] `superopt.hpp` と `api::superoptimize_expression` を追加
- [x] `saikyo-fp expr superopt` CLI を追加
- [x] 代数的簡約と丸め依存簡約の証明付きテストを追加
- [x] Validation posted

## Files / dependencies

`packages/saikyo-fp/include/superopt.hpp`, `include/saikyo_api.hpp`, `tools/saikyo-fp/{cli.cpp,cli.hpp,commands_expr.cpp}`, `tests/superopt_test.cpp`, `tests/cli_smoke.cmake`, `README.md`, `docs/cli.md`, `AGENTS.md`
