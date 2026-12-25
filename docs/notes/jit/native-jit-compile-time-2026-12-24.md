# native JIT のコンパイル時間削減（2026-12-24）

対象は `XYO_JIT_BACKEND=native` の build / passes / lower。生成コードは変えない。

## 結果（`XYO_NATIVE_TIMING=1`、3 回の中央値、4 並列実行、ms）

| 対象 | スクリプト | build | passes | lower | 合計 |
| --- | --- | --- | --- | --- | --- |
| algo100 | 100 | 83.0 → 51.6 | 192.2 → 106.2 | 216.8 → 145.3 | 494.2 → 304.7 |
| 実プロジェクト 5 本 | 48 | 2244.1 → 40.2 | 23.4 → 7.6 | 38.5 → 25.6 | 2306.8 → 74.3 |

## 変更

- **型解析**（`frontend_analysis.cpp`）: スクリプトごとに全プロジェクトを走査していた。
  `Blocks::revision()` をキーに事実表を 1 回だけ作り、変数にもリストにも触れない
  モジュールでは解析自体を省く。
- **`Blocks::getProcedureDefinition`**: proccode ごとの全ブロック走査を 1 パスの索引へ。
- **再帰判定**（`scratch_build.cpp`）: 手続き本体の走査を手続きごとに 1 回へ。
- **pass**: `replaceAllUses` の反復を一括置換へ、DCE を使用数ワークリストへ。
- **共通**: `OpName` でリテラル比較をインライン化、`AttrMap` を透過比較へ。
- **lower**: 走査しない `std::map<Key,…>` を `FlatMap` へ、即値表を逆引き付きへ。

## 確認方法

`XYO_NATIVE_DUMP=1` の IR と `aot --obj` のバイト列を変更前後で比較した。比較時は次を除外する。

- 文字列定数の bits と `bc` 属性にはヒープアドレスが入る。
- xmm 再読込の順序は `std::map<Key,…>` のポインタ順に従うため、確保順が変わると
  `movsd` の並びだけが変わり得る（034_rk4）。
