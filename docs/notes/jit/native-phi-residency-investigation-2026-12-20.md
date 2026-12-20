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

## 決定的な計測（2026-12-20、pinned docker、merged-main）

| bench | native avg ops/ms | LLVM avg ops/ms | 比 |
|---|---|---|---|
| math_collatz | ~104k | ~559k | 5.4x |
| math_round | ~135k | ~318k | 2.4x |
| math_expsqrt | ~57k | ~71k | 1.2x |

math_round は分岐のない直線 fp ループなのに 2.4x 開いている。
**def ごとの write-through store と use ごとの load というメモリ往復が
全 fp ループ共通の baseline コスト**で、phi レジスタ常駐はこの成分を
消す本命として正しい。collatz の残り ~2x は cmp.guarded/mod/分岐構造。

## 実装設計（xmm 常駐 f64 phi）

前提の確認済み事実:
- x86 native backend に deopt/OSR は存在しない
- warp_yield の handoff は operand を ldD/ldI 経由で Variable へ spill
  し、再開時に Variable から result スロットへ reload する。SSA スロット
  がループ中にメモリ正しさを要求される場面は無い（ldD/stD が位置を
  抽象化している）
- f64 phi は heap pointer を含まないので GC 走査の対象外
- xmm は全て caller-saved。call をまたぐ値は全て clobber される
- 既存機構: `xaReloadAll`（call 後の reload）、`loopHasHotCall` 判定、
  write-through な xa 割付の ldD/stD 経路は既に register-aware

設計:
1. hot path に無条件 call が無いループ（`!loopHasHotCall`）で、f64 の
   block-arg phi に専用 xmm（xmm8-15 から）を常駐割付する
2. stD/stI は常駐 phi へのメモリ write を skip（xmm のみ更新）
3. cold path を含むループ内の全 call サイトで、call 前に常駐 phi を
   スロットへ spill、call 後に reload（cold path でのみ実行されるので
   hot path コストゼロ、既存 xaReloadAll の枠組みに spill を足す形）
4. warp_yield の pass-through コピーと backedge の edgeCopyPhis は
   スロット経由ではなく xmm 直接の movsd にする（要: parallelCopySlots /
   edge copy 経路の register-aware 化）
5. ループ出口で xmm → スロットへ書き戻す（後続がスロットを読むため）

リスク: emitter の正しさに広く関わる。cold path の洗い出しが網羅的で
ないと破綻するため、まず 1 ループ形（xyo.while warp 内、cond/body が
入れ子 region を持たないか if のみ）に限定して検証する。

## 実装メモ（emitWhile 構造の調査結果）

- 整数/value phi は既に callee-saved r12-r14 へ pin される機構がある
  （emitWhile 内 `kPinRegsW`、最内ループのみ）。**問題は f64 phi のみ**:
  SysV に callee-saved xmm が無いため同じ手が使えない
- xa（write-through xmm）は xmm4-15 を使う。常駐 phi はこのプールと
  調整が必要（例: 常駐は xmm12-15 優先、xa は残り）
- write-through な phi 割付が悪化した理由の特定: phi スロットは
  edge copy（parallelCopySlots のメモリ並行代入）で更新され stD を
  通らない。xa 割付すると ldD は xmm を読むが、edge copy のたびに
  xaReloadPhis がスロットから xmm を復元するロードを足すため相殺
  される。**backedge で新値を phi xmm へ直接 movsd し、reload と
  メモリ往復の両方を消すのが本質**
- pass-through コピー（entry/cond→body）は slot 併合で既に src==dst
  の no-op になっており cost ゼロ。実コストは backedge のみ
- 入口: entry edge copy はスロットへ書く → ループ開始時に 1 回だけ
  slot→xmm ロード（ループ外なので無料）
- 出口: ループ結果は phi スロット経由で読まれる → exit で 1 回だけ
  xmm→slot 書き戻し（無料）
- ループ内 call（cold slow path のみ存在し得る）: call が xmm を
  破壊するため、call 前に全常駐 phi を xmm→slot spill、call 後に
  reload。callSym をフックすれば網羅できる。cold path だけで実行
  されるので hot path コストゼロ。`loopHasHotCall` が false のループ
  に限定すれば hot path に call は存在しない
- warp_yield handoff は operand を ldD 経由で Variable へ spill、
  再開時に Variable から result スロットへ reload するため SSA
  スロットの途中正しさは不要。GC は f64 に無関係。deopt/OSR は
  x86 native に存在しない

## 実装設計の最終形（callSym フック発見後）

`callSym` は既に全 call の後で `xaReloadAll()` を呼ぶ（write-through
スロットから復元）。これを利用する:

1. f64 phi を `xmmAlloc` に常駐割付（`xaReloadAll`/ldD の既存経路が
   そのまま効く）。xmm15 から逆順に取り computeXmmAlloc 側は使用中
   レジスタを skip するよう調整
2. `callSym` の call **前**に常駐 phi の xmm→slot spill を足す。
   これで memory は常に正しく、既存の reload-after-call でxmm が
   復元される。cold path のみコスト
3. backedge の `edgeCopyPhis` で常駐 dst phi はメモリ write を skip
   し、source を phi xmm へ直接 movsd。source が常駐 phi を読む
   ケース（非 invariant pass-through）は並行代入が壊れるので常駐化
   自体を bail
4. `xyo.if` や cond→body copy で source が常駐 phi のときは xmm 経由
   で読む（ldD と同様）
5. ループ出口で xmm→slot を 1 回書き戻してから exit edge copy
6. `emitCoroSuspend` でも同様に suspend 前 spill が必要（resume 後の
   xaReloadAll は既存）

## 実装 WIP（2026-12-20、commit "wip(jit): xmm-resident f64 phi experiment"）

実装済み: callSym 前 spill / emitCoroSuspend 前 spill / edgeCopyPhis
の xmmDirect・fallback・xmmSrc 処理 / xaReloadPhis の resident skip /
emitWhile での割付（xmm15-12、backedge src が非 block-arg の f64 phi
のみ、invariant・pinned 除外）/ 初期ロード / exit writeback。

**現状: collatz がハング（timeout、crash ではない）**。デバッグ仮説:
1. 最も怪しい: ループ内に call が無くても cond 評価が phi を ldD
   以外で読む経路（cmp.guarded の boxed bits 参照等）があると stale
   メモリを読み条件が永久に偽/真になる
2. xmmDirect の ldD(src) が xmm0 を汚し、同じ edge 内の後続コピーに
   影響する可能性
3. slotForKey/slots の不整合で spill が別スロットに書いている可能性
4. warp_yield の noHand pass-through edgeCopy（edgeCopyPhis ではなく
   素の edgeCopy）が resident phi 絡みのスロットを stale コピー
5. そもそも collatz の while が xyo.while ではなく chunk 化された
   xyo.repeat 等で、想定外の経路に割付が効いている可能性

次の手順: XYO_NATIVE_DUMP で生成コードを見て backedge 周りを確認、
または割付を 1 個だけに絞って再現するか確かめる。

## macOS/native 計測に伴う既定無効化（2026-12-20、MACOS-002）

`JIT_BACKEND=native` の scratch-bench 検証では、resident phi 有効時は
`math_mandel` に加えて `app_raycast` も終了しないことを確認した。
`app_raycast` は `rc_mx` などが 1 回だけ更新されて停滞し、interpreter の
checksum 24094 に対し native が進まない。baseline を
`XYO_MLIR_NOPROMOTE=1` で実行すると全 47 行が checksum 一致で完了する
ため、少なくとも numeric promotion なしの経路は正しい。一方、promotion
を残して resident phi だけ無効化した構成でも全 47 行が checksum 一致で
完了したため、実害は resident phi lowering と promotion が作る f64 phi
の組合せにある。

Linux x86-64・1 ランの参考値では、正しい baseline
（`XYO_MLIR_NOPROMOTE=1`）の official score が 171,894、resident phi を
既定無効化した候補が 198,738（1.156×）で、非 scheduler 47/47 の
checksum が一致した。候補では `math_mandel` 51.3k→84.5k ops/ms、
`app_projection` 198→305、`list_replace` 160k→240k。`app_raycast` は
7.64k→7.24k と単発ではわずかに低下したため、最終採否は GitHub Actions
macOS x86-64 の interleaved rounds で確認する。

この結果から resident phi は既定無効とし、既存コードは実験用の
`XYO_NATIVE_RESIDENT_PHI=1` 指定時だけ有効にする。`XYO_NATIVE_RESCAP`
を使う別ブランチの same-slot reload 修正を当てても raycast の停滞は
解消しなかったため、既定再有効化にはさらなる修正と checksum/性能の
両面検証が必要。

## ARM 対応マージ後の再評価（2026-12-20、MACOS-002）

main の AArch64/native lowering 統合（`d93762d`）には phi edge ごとの
選択的 reload（`xaReloadPhisOnEdge`）が入り、同じ x86-64 環境では
resident phi 有効のまま scratch-bench performance 47/47 が完了する
ようになった。したがって上記の「既定無効化が correctness 修正」という
判断は現行 main にはそのまま適用できない。

同一バイナリで `XYO_NATIVE_RESIDENT_PHI=1`（on）と無効（off）を
interleaved 3 rounds で比較すると、off は `math_mandel` +68.5%、
`math_collatz` +39.4% だった一方、loops/variables/applications が広く
低下し、scheduler を除く compute total は on→off で 0.903×
（round range 0.835×..1.112×）だった。checksum は非 scheduler 47/47 で
一致した。現時点では resident phi の全面的な既定無効化は性能回帰なので
採用しない。macOS arm64/x86_64 で別傾向が出るかだけを CI で確認し、
採用する場合はアーキテクチャまたはループ形状で限定する。

## GitHub Actions macOS 同一バイナリ計測（2026-12-20、MACOS-002）

`macos-15`（arm64）と `macos-15-intel`（x86_64）で、同一ビルドを
`XYO_NATIVE_RESIDENT_PHI=0/1` interleaved 3 rounds で実行した。base 側を
別ビルドしない方式なので、コード配置差と main 側の macOS build break は
結果に混入しない。

結果は両アーキテクチャで Linux x86-64 の事前計測と逆だった。resident on
では `sched_threads` が全 round で 404 ops / checksum 101 に停滞し、
resident off では数百万 ops まで進行した。非 scheduler の checksum は
47/47 で一致したが、scheduler workload の停滞が再現する以上、現行の
resident phi lowering は実用上 broken と判断する。

性能も resident off 側が悪くない。compute total（scheduler 除外）の
on→off 換算は macOS arm64 で約 1.019×、macOS x86_64 で約 1.081×だった。
`math_mandel`/`math_collatz` は on 側が速い一方、loops/strings/raycast
などの退行が大きく、少なくとも全面有効化の利益はない。

したがって既定無効（`XYO_NATIVE_RESIDENT_PHI=1` の場合のみ有効）を
採用する。これは性能チューニングというより、macOS で再現した scheduler
停滞の回避と、compute total が少なくとも悪化しないことの確認に基づく。
再有効化する場合は sched_threads の停滞修正が先決で、その後にループ形状
限定の選択的常駐を検討する。
