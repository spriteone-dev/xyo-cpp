# native backend: write-through xmm 割付の使用回数しきい値（2026-12-19）

## 目的

`math_collatz` に代表される loop-carried f64 phi の native/LLVM 差を縮める。
対象は callee-saved pin ではなく、MIR SSA 値へ割り付ける write-through xmm
割付の cost model。

## 変更

`lower_native_regalloc.cpp` の `computeXmmAlloc` で、ループ内 use が 4 回
未満の f64 SSA 値を xmm 割付対象から外す。

write-through xmm では memory store は残り、def 側の `movsd xmmN,xmm0` が
確実に増える。use 側も算術 consumer は xmm0/xmm1 に入れる必要があるため、
allocated register からの copy を追加するだけで memory load を常に消せる
わけではない。2〜3 回程度の使用では、store forwarding の効いた memory
経由より遅い。

## 計測

focus project（`math_expsqrt` / `math_collatz` / `math_round` / `math_trig`、
`XYO_JIT_MODE=eager`、Ubuntu 24.04 container、4 回交互実行、ops/ms）:

| benchmark | baseline native median avg | baseline native median best | 変更後 native median avg | 変更後 native median best | checksum |
|---|---:|---:|---:|---:|---|
| math_expsqrt | 73478.0 | 76543.1 | 74917.3 | 76193.8 | 718102 |
| math_collatz | 104696.8 | 118240.1 | 119245.2 | 122035.2 | 3142 |
| math_round | 165887.4 | 177622.5 | 167121.9 | 183485.3 | 47241333 |
| math_trig | 24664.7 | 25222.8 | 24088.5 | 25297.0 | 421876317 |

`math_collatz` では median avg が約 14% 向上した。best は揺れが大きいが
4 回とも baseline 側を上回った。debug 出力では collatz loop-carried phi
（use 2〜3）が候補から外れ、use 5 の別 SSA 値だけが xmm に残ることを
確認した。

full performance suite では非 scheduler 系 checksum が baseline と一致した。
scheduler 系 checksum は時間依存で run ごとに変わるため比較対象外。

## 正しさ

parity suite（`xyo play` + SDL offscreen）は LLVM 2642/2656、native
2640/2656 で、前段と同じ既知の glide timing 差だけだった。write-through
xmm は読み取り専用の加速 copy であり、memory slot は常に更新されるため、
割付を外しても意味論は変わらない。

## 残課題

- write-through xmm を完全無効化する `XYO_NATIVE_NOXMM=1` は一部 workload
  では速いが、全体的には退行する。use 4 以上や cross-call で利益が残る
  値が存在するため、単純な全面無効化はしない。
- loop-carried phi の callee-saved pin と boxed/f64 shadow pair の memory
  traffic はまだ残る。次は pin 側の cost model を単独で検証する。
