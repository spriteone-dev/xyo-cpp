# native backend: math table inline 化と xmm 割付調整（2026-12-19）

## 目的

scratch-bench performance suite で LLVM backend が native backend を大きく
上回る数学・リスト系ベンチマークの差を縮める。対象は主に
`math_expsqrt` / `math_round` / `math_trig` / `list_read` / `list_replace`。

## 変更

1. `xyo.mathop.f` の helper call を hot call として数え、call を含むループで
   write-through xmm 割付による全 xmm reload を避ける。
2. ループ内 1 回だけ読まれる一時 SSA 値を xmm 割付対象から外す。
   write-through store に reg-reg copy が加わり、メモリ forwarding より遅い
   ため。
3. `xyo_math_ln` / `xyo_math_exp` / `xyo_math_pow10` に、既存 MATH-007/008 と
   同じ格子 table を追加する。table は fallback と同じ `jsnum::jsLog` /
   `v8math::exp` / `std::pow` で実行時初期化するので bit 差を入れない。
   既存の `XYO_JIT_LOG_TABLE=0` / `XYO_JIT_EXP_TABLE=0` /
   `XYO_JIT_POW10_TABLE=0` で個別に無効化できる。
4. native JIT では上記 table 判定を inline 化し、hit 時は helper call 自体も
   省く。AOT では process 内アドレスを埋め込めないため helper call のまま。
5. 非 NaN 証明を拡張し、有限非零定数での除算、abs/floor/ceil/atan、
   exp/10^ の結果について不要な NaN heal を省く。

## 計測

focus project（`math_expsqrt` / `math_collatz` / `math_round` / `math_trig`、
`XYO_JIT_MODE=eager`、Ubuntu 24.04 container、ops/ms）:

| benchmark | native 変更前 focus | native 変更後 focus | LLVM 変更後 focus | LLVM/native 変更後 |
|---|---:|---:|---:|---:|
| math_expsqrt | 13098.356 | 79379.147 | 88781.082 | 1.12x |
| math_collatz | 89695.49 | 123079.018 | 726899.688 | 5.91x |
| math_round | 87422.002 | 186463.594 | 360887.452 | 1.94x |
| math_trig | — | 24220.560 | 37756.626 | 1.56x |

full performance suite は共有 VM 上で空ループ系が 30% 程度揺れるため、
単発値の几何平均ではなく focus project と checksum を優先した。full suite
でも `math_expsqrt` は best 18564.367 → 51980.228 ops/ms（2.80x）、
`list_read` は 131584.233 → 176599.848 ops/ms（1.34x）だった。

## 正しさ

- table hit は「fallback と同じ関数で作った値」を「入力 bit が同じときだけ」
  返す。ULP 隣接値・NaN・±Inf・文字列入力は fallback / 既存変換を通る。
- inline table 化で index を保持する GPR は `r8`。`rax` は `loadDConst` が
  使うため、初版は scale 再構成用定数の load で index を壊して SIGSEGV した。
- scheduler 系 checksum は時間依存で run ごとに変わる。非 scheduler 系の
  checksum は full performance suite で一致した。
- native backend wrapper で `jit_log_table_ssa.py` / `jit_exp_table_ssa.py` /
  `jit_pow10_table_ssa.py` を実行し、warp/non-warp × eager/hotspot ×
  table ON/OFF の出力一致を確認した（295/241/241 出力の全組合せ）。
- parity suite（`xyo play` + SDL offscreen）は LLVM 2642/2656、native
  2640/2656。差は既知の glide timing 2 件だけで、sound/looks の失敗は
  両 backend 共通の環境依存だった。

## 残課題

- `math_collatz`、`app_brainfuck`、`str_letter`、リスト系の大きな差は残る。
  主因は loop-carried phi / fence crossing SSA の write-through memory traffic
  と限定的な register allocation で、今回の math table 化では解けない。
- NaN heal は意味論上必要な箇所が残る。symbolic copy forwarding を branch
  merge をまたいで安全に保つ仕組みが別途必要。
