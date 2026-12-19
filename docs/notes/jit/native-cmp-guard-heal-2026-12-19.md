# native cmp.guarded fast path の冗長 NaN heal 除去（2026-12-19）

## 変更

`xyo.cmp.guarded(bitsA,bitsB,dA,dB)` の numeric fast path で、対応する
f64 影 `dA/dB` を `loadF64Healed` ではなく生の `ldD` で読む。

`cmp.guarded` の影は bits に対応する numeric shadow で、`box.f` は NaN を
canonical `kNan` タグへ分ける。したがって bits 側が plain-number fast
path に入った時点で、対応する影は非 NaN。slow/checkNum 側はこのロードを
通らず `numericDone` へ戻るため、fast path だけ heal を省略できる。

## 計測

対象は scratch-bench `math_collatz` だけを残した派生 fixture。
Docker Ubuntu 24.04、`XYO_JIT_MODE=eager`、`XYO_JIT_BACKEND=native`、
`--cpuset-cpus=5`、base/new を 8 回交互（順序も反転）。

| 指標 | base | new | paired median ratio |
|---|---:|---:|---:|
| ops/ms median | 88628.6 | 131903.3 | 1.431x |
| best ops/ms median | 114698.6 | 137840.8 | 1.208x |

checksum は全 run `3142` で一致。VM 負荷による変動が大きいので平均側の
比率は上限寄りだが、best 側でも全 pair で 1.17x 以上だった。

静的には collatz loop で 333→327 instructions、`ucomisd` 15→13、
`xorpd` 8→6。命令数以上に効く主因として、データ依存の collatz 分岐と
heal の `jnp` が branch predictor 資源を取り合わなくなることが疑われる。

## correctness

- focus benchmark の checksum は全一致。
- full performance suite では非 scheduler benchmark の checksum が全一致
  （scheduler 系は従来通り時間依存で変動）。
- parity suite native: `2650/2656`。失敗は既知の Glide timing 2 件と
  Looks size bounds 4 件のみで、比較/演算系の新規失敗なし。

## 残課題

collatz の loop-carried boxed/f64 pair はまだメモリ経由のコピーが多く、
LLVM との差は大きい。次は phi copy 自体の削減または hot loop 内の
f64 レジスタ常駐が必要。
