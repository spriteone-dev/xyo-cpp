# native loop-carried phi 常駐化の調査（2026-12-20）

PR #18 マージ後の native vs LLVM 残差（math_collatz で約 5x）について、
loop-carried phi の xmm 常駐化を試みた結果と構造分析の記録。

## 試したこと

`computeXmmAlloc` の phi 閾値を `inside < 4` から phi のみ `inside < 2` に
緩めた実験。xyo_native_0_p1（collatz while を含む手続き）で phi 2 個
（uses 3 / 2）が実際に割り付いたことを XADEBUG で確認したが、
cpuset 固定の pinned A/B（6 ペア）では base median avg 約 82k に対し
exp 約 72k ops/ms と**悪化**したため revert した（両者とも checksum 3142
で一致）。生成コードは hot loop 内で movsd が 49 → 58 に増えていた。

## なぜ write-through xmm は phi に効かないか

write-through はメモリを常に正しく保つ設計（handoff/deopt がスロットを
読むため必須）なので、def 側の store は消えない。xa 割付はその store に
加えて reg-reg copy を**増やす**だけで、use 側も多くは xmm0/xmm1 への
move が要るためメモリロード（store forwarding で 4-5 cycle）とほぼ
同コスト。def:use が 1:2-3 の phi では純損失になる。

## コピー除去の現状（既に効いているもの）

静的解析で判明した既存機構:

- `aliasWhileBackedgeSlots`: while backedge で phi スロットを本体 def の
  スロットに併合し、edge copy を src==dst no-op 化する
- `xyo.warp_yield` の pass-through 結果は operand とスロット共有
- `unifyXaSlots` でスロット共有値は同じ xmm に統一される

つまり backedge 周りのコピー連鎖はかなり消えている。残っているのは:

1. cond → body の edge copy（while 条件通過時に毎反復。pass-through でも
   body phi は別スロット）
2. `xyo.if` 合流コピー（branch 結果 → if result。collatz では毎反復 1 回）
3. 全 def の write-through store と全 use の load 自体

## 構造的な結論

- math_expsqrt は PR #14 後に LLVM 比約 1.1x まで来ている。直線的な fp
  ループでは native は既に LLVM に近い。collatz/brainfuck/list 系の
  4-6x は**分岐・cmp.guarded・mod・merge copy を含むループ**に集中
  している。
- LLVM は生成 IR に対して最適化パス（LICM・dead code elim・レジスタ
  割付・type check  hoist）が効く。native はテンプレート emitter なので
  この差は構造的で、write-through 閾値の調整では埋まらない。
- 本当に phi をレジスタ常駐させるには「yield/handoff 時だけスロットへ
  materialize する」アーキテクチャ（write-through をやめ、due point の
  cold path で spill）が必要だが、deopt/handoff の正しさに関わる大きな
  変更になる。

## cond → body 共有の実験（追記: 不採用）

body phi を cond phi とスロット共有する実装を試した。共有は実際に発火
する（collatz while で 4/4 index）が、生成コードは baseline と**同一
サイズ・同一命令統計**だった。つまり pass-through のコピーは既存機構
で既に no-op 化されており、この方向に削減余地は無かった。revert 済み。

## 生成コードの静的観察メモ

- cmp.guarded の fast path は bits 型チェック（cmp/jge）+ movq で
  operand あたり 4-6 命令。2 反復ごとに 2 回出る collatz では無視でき
  ないが、分岐は完全予測なので大きな bottleneck ではない可能性が高い
- outer repeat 本体の prologue（getvar/to_num/boxed sub/select）に
  helper call が多数出る。inner while の反復数が多いベンチでは影響は
  小さいが、反復数の少ないループではこちらが支配し得る
- backward jump 解析では inner while と outer repeat を区別しにくい
  ため、動的プロファイル無しの静的推測には限界がある（VM では
  perf_event_paranoid=4 で perf 不可）

## 次に有効そうな方向（未実施）

1. 本命: phi のレジスタ常駐（materialize-at-yield 的な限定版。
   write-through をやめ、hot path に無条件 call が無いループで phi を
   xmm に保持し、due/exit/handoff の cold path でのみ spill する）
2. cmp.guarded の bits 型チェックを loop-invariant として扱うには
   multi-versioning（入口で 1 回チェックして最適化 loop へ分岐）が必要で、
   これも構造的な変更になる
