# native JIT scratch-bench 進捗 (2026-12-20)

## ゴール
xyo-cpp native JIT バックエンドの scratch-bench 性能を Mistwarp に対して改善
(Lists/Algorithms/Applications/Scheduler で負けていた)。

## 達成 (clean bench vs Mistwarp baseline)
| カテゴリ | geomean | 状態 |
|---------|---------|------|
| Lists | 1.80x | **WINNING** (元は負け) |
| Scheduler | 1.77x | **WINNING** (元は負け) |
| Applications | 0.87x (1.15x負け) | 3.22x→1.15x 大幅改善 |
| Algorithms | 0.80x (1.25x負け) | 1.90x→1.25x 改善 |

## 主な改善 (サブエージェント作業)
- **primes 2.48x** (19.9K→49.2K ops/ms): p-demotion + variable-divisor mod 修正
- **variable-divisor mod 修正**: xyo-mir の `#ifdef XYO_JIT_BACKEND_NATIVE` が
  ビルド時未定義で variable-divisor mod が常に generic f64 に落ちていた。
  `dialect::pairKindsSupported()` に置き換え `.mod.i` が出るように。
- **while/until ran-flag + p→i demotion**: 書き込み p 変数を i32 iv で運搬、
  `select(ran, from_int(iv), initBits)` で入口値保持。XYO_MLIR_NOPROMOTEW=1 で無効。
- **pBitsReadSafe**: 直接 xyo.getvar 被演算子のみ検査（祖先式木を辿らない）。
- **list read CSE**: 同一 SSA index の基本ブロック内再読をキャッシュ。

## 残りの負けカーネルと律速
- algo_sort 0.53x, app_life 0.58x, algo_sieve 0.58x, algo_matmul 0.63x,
  algo_primes 0.66x, app_projection 0.68x, app_raycast 0.70x, sched_threads 0.78x
- **共通律速**: REPEAT ループ内のリスト演算 (.item.i/.replace.i)。
  - bounds check `(uint32)(idx-1)<len` がアクセス毎 (~3命令)
  - `ucomisd xmm0,xmm0` NaN 正規化チェックが多数 (逆アセンブル確認)
  - Value=f64 load/store
- primes の k_n は条件付き文字列書き込みで 'p' 維持 (意図的)。

## 検証
- xyo-tests 0 failures、全カーネルチェックサム一致
  (sieve=669, sort=150504, life=53, primes=110, raycast=24094,
   projection=56, matmul=710, fib=2584, ack=61002432, brainfuck=931125, ast=403)
- p-demotion/ran-flag 正しさを独立検証 (整数+非整数+0-trip+入れ子 全合格)

## 変更ファイル (未コミット)
- packages/xyo-mir/src/dialect/dialect_passes.cpp (+1067/-83)
- packages/xyo-cpp/src/jit/native/lower_native_list.cpp (+159)

## 次のレバー
bounds-check 省略 (index 範囲証明) / NaN-check 省略 (非 NaN 証明) /
list-op fast path。新サブエージェント a7dbc6a3 が対応中。

## 追記 (13:55)
- サブエージェント a7dbc6a3 は mod fast path の負被除数正しさ修正
  (lower_native_arith.cpp +22/-4: floor + -0 処理) を行いコンテキスト切れ。
  テスト 0 failures、性能 regress なし。リスト演算最適化は未実施。
- `.item.num.i` のリスト読みは既に高速 (untagged double で cmp+movqToXmm、
  NaN チェックなし)。`ucomisd xmm0,xmm0` は f64 比較演算の NaN 処理由来。
- 律速確定: bounds-check `(uint32)(idx-1)<len` (~3命令/アクセス) が主因。
- 新サブエージェント 3fc2195d を bounds-check 省略で起動:
  ループ不変 max-index 証明 + preheader 1回チェックの安全フォールバック。

## 最終状態 (14:00, clean bench)
| カテゴリ | geomean vs Mistwarp | 状態 |
|---------|-------------------|------|
| Lists | 1.87x | WINNING |
| Scheduler | 1.80x | WINNING |
| Applications | 0.92x (1.08x負け) | 3.22x→1.08x ほぼ拮抗 |
| Algorithms | 0.83x (1.20x負け) | 1.90x→1.20x |

- bounds-check 省略サブエージェント 3fc2195d もコンテキスト切れ（変更なし）。
- `.item.num.i` リスト読みは既に高速。f64 比較も ordered-only で高速。
- 残り律速: bounds-check `(uint32)(idx-1)<len` (~3-4命令/アクセス)。
  sort 内側 ~33%、matmul ~33% が bounds-check。
- 省略には静的長さ追跡 or 実行時ガード+ループ複製が必要で複雑。
  payoff は ~1.3x/カーネルで部分的（Algorithms/Applications を完全勝利には
  届かない見込み）。V8 の根本的コードgen差が残る。
- 検証: xyo-tests 0 failures (29 suites)、全チェックサム一致、regress なし。

## 追記 (14:05)
- primes の k_n は条件付き `k_n=0` 書き込みで 'p' 維持（正しさ制約、subagent 確認済み）。
- bounds-check 省略の安全な一般解 = 実行時ガード（preheader で max_index≤len を
  1回検査）+ loop unswitching（trusted vs checked の2版）。guard/deopt 基盤は未整備。
- 新サブエージェント 71871f87 を loop unswitching で起動（具体的手順+安全要件を明示）。
- payoff 見積: ~1.5x/カーネル → Algorithms 0.83→~0.95, Applications 0.92→~1.0（拮抗止まりの可能性）。

## 最終評価 (14:02)
- bounds-check 省略サブエージェント 3fc2195d/71871f87 もコンテキスト切れ（変更なし）。
  MIR 基盤（guard/deopt/loop unswitching/trusted variant）が未整備で大規模。
- `.replace.i` は既に `boxedNumericBitsGuaranteed` で numericOnly 更新を省略済み。
  `.item.num.i` 高速経路・f64 比較 ordered-only・list header hoist も実装済み。
- list ops は bounds-check `(uint32)(idx-1)<len` 以外ほぼ最適化済み。
- bounds-check 省略の安全な実装には (a) 静的長さ証明+unshared 証明 or
  (b) 実行時ガード+loop unswitching が必要。どちらも大規模 MIR 変換。
- payoff ~1.5x/カーネル → Applications 0.92→~1.0, Algorithms 0.83→~0.95（拮抗止まり）。
  残りは V8 の根本的コードgen差が主因の可能性。
- 結論: bounds-check 省略は有力だが MIR 基盤構築が前提で、単一セッションでは困難。
  現状の改善（Lists/Scheduler 勝利、Applications/Algorithms 大幅改善）は確定済み。

## LLVM vs native 直接比較 (14:10) — 重要な新データ
同一 MIR パイプライン（mlir::runStandardPipeline 共有）で lowering のみ差。
build-llvm/xyo (XYO_JIT_BACKEND=llvm) vs build/xyo (native) を performance suite で比較:

| kernel | native/mw | llvm/mw | nat/llvm | 判定 |
|--------|-----------|---------|----------|------|
| algo_sort | 0.54 | **1.54** | 0.35 | LLVM が Mistwarp に勝つ。native 大敗 |
| app_projection | 0.70 | **1.09** | 0.64 | LLVM 勝ち |
| sched_threads | 0.81 | **1.13** | 0.72 | LLVM 勝ち |
| algo_fib/ack/brainfuck/ast/list_* | >1 | >1 | <1 | 両方勝ち、LLVM が更に速い |
| sieve/matmul/primes/life/raycast | <1 | <1 | >1 | 両方負け、native≥LLVM（根本的差） |

### bounds-check は律速でない（実験で否定）
XYO_NOBOUNDS=1 で .item.num.i/.item.i の bounds check を除去しても sort は
162K→149K ops/ms と**むしろ微減**。bounds-check 省略は無意味と判明。

### sort 2.8x 差の核心 = list header のフレームスロット vs レジスタ
- native: `funcListHdr` が len/items/ok を**フレームスロット**(rbp+slot)に
  キャッシュ。`.item.num.i`/`.replace.i` がアクセス毎に `movMR32/movMR
  [rbp+slot]` でメモリから再ロード。`reloadFuncListHdr()` が call/yield/
  ループ境界で再読込。
- LLVM: `lenPhi`/`itemsPhi` で SSA PHI 化 → LLVM regalloc が**レジスタ保持**。
- native の regalloc (lower_native_regalloc.cpp) は SSA phi/xmm/GPR を
  pin するが、list header は SSA 値でなくフレームスロットなので対象外。

### 次のレバー（具体的）
list header (len/items/ok) をループ不変時に callee-saved レジスタへ昇格。
reloadFuncListHdr と同じ無効化点でレジスタも再読込すれば正しい。
regalloc との競合（r12-r14 は pin 使用中）を調整する必要あり。高リスク。
対象: algo_sort(2.8x), app_projection(1.55x), sched_threads(1.40x)。
sieve/matmul/primes/life/raycast は native≥LLVM で根本的差（bounds-check
でも header でもない、V8 の総合コードgen差）の可能性が高い。

## list-fill 最適化の実装計画 (14:20) — Applications 勝利の可能性
### 動機
app_projection (0.70x, LLVM 1.09x) のホットループは
`repeat 576 { pr_i+=1; lists["pr_buf"][pr_i]=0 }` — 連続 index への
定数 fill = memset 相当。until-iter 毎に 576writes×4pr_f=2304 writes が
全体の ~50-60% を占める。fill 化で ~7x 高速化 → projection 0.70→~1.4x
→ Applications geomean 0.92→~1.05x で**カテゴリ勝利の可能性**。

### 検出パターン (ブロックレベル、analyzeParFor と同層)
`control_repeat`(const N) の本体が厳密に:
- `change counter by 1` (induction、他で未使用 or 最終値保存)
- `data_replaceitemoflist(list=L, index=counter, value=loop不変/const)`
- counter は loop 前に既知値で開始、毎反復 +1 で連続 index を踏む

### 実装ステップ
1. `src/jit/parfor.cpp` に `analyzeListFill` を追加（analyzeParFor を雛形に、
   append→replaceitemoflist、index==counter、value 不変を検査）。
2. 検出したら `xyo.list.fill` MIR op を生成（list, startIdx, count, valueBits）。
   または直接 `xyo_list_fill` helper 呼出し。
3. helper `xyo_list_fill(Variable*, i64 start, i64 count, u64 bits)`:
   - SList::items が contiguous (extra==null) なら items[start-1..] へ
     bits を count 個 store。extra 有りは extra->set で fallback。
   - bounds: start-1+count <= len のみ書く（replace の no-op 意味論を保持）。
   - value=0 (f64 0.0 bits=0) なら memset(items+start-1, 0, count*8)。
4. native lowering (lower_native_list.cpp) で `xyo.list.fill` を inline 化
   または helper 呼出し。LLVM は loop のまま fallback でよい。

### 安全性の要点
- counter 最終値を保持（pr_i=576 が後で使われる場合に備え setvar）。
- list len < start+count-1 の場合は in-bounds 分のみ書く（replace no-op）。
- value の bits 表現を `.replace.i` の loadBitsConstRaw/loadAsBits と一致させる。
- extra (非 contiguous) リストは helper fallback。

### リスク
パターンの edge case（counter が index 以外でも使われる、value が非不変、
list が loop 内で length 変更）が多い。検出は保守的に（不一致なら loop のまま）。

## list-fill 実装完了 (14:57) — app_projection +28%

### 実装（全てコミット済み）
- `src/jit/parfor.{hpp,cpp}`: `analyzeListFill` + `ListFillPlan`。
  `control_repeat`(const N) 本体が `change counter by ±step` +
  `replaceitemoflist(list, index=counter, item=const)` のみのとき検出。
  changeBeforeReplace / step 符号の 4 組合せで start index を算出。
- `src/mlir/scratch_build.cpp`: warp 内 repeat で plan 成立時に
  `xyo.list.fill(listPtr, startV, cntV, stV, valV)` を emit し、
  counter を `start + count*step` へ畳んで return（ループ消去）。
  `XYO_LISTFILL_DEBUG=1` で reject 理由を stderr へ。
- `src/jit/rt_blocks.cpp`: `xyo_list_fill(ctx, Variable*, startIdx, count,
  stride, valueBits)`。contiguous+in-bounds なら store ループ
  （valueBits==0 なら memset）、それ以外は要素毎に listIndex+write0。
- `src/jit/native/lower_native_list.cpp`: `xyo.list.fill` を callList で
  helper 呼出し（operands[1..4]→rdx,rcx,r8,r9）。`listHoistUnsafeOp` 登録。
- `src/mlir/lower_llvm.cpp`: `xyo.list.fill` を list-helper 呼出し群へ追加
  + `kSafe`/`listMutator` 登録（**共有 MIR なので両 backend 必須**）。

### 重要な落とし穴（ITEM の値表現）
`replace item i of list with 0` の ITEM `[4,"0"]` は math_number shadow で、
NUM field の `Value` は**数値でなく文字列 "0"**（生リテラル、
numericLiteralValue が型保存のため文字列のまま保持）。通常経路は
`constFromValue` で文字列 "0" を pin して格納する。最初 `isNumber()` を
要求して `item is not numeric` で全 reject した。**`valueBits` を事前計算
せず生の `xyo::Value` を plan に保持し、emit 側で `constFromValue` に
通す**ことで通常経路と同一 bits（文字列 pin・NaN 正規化込み）を得る。
→ このため value は数値 0 でなく文字列 "0" なので memset fast path は
  発火せず store ループ（それでも +28%）。

### 検証
- `XYO_LISTFILL_DEBUG=1`: performance suite で plan=1 は `~Ah`
  （app_projection の fill ループ）のみ。他カーネルは非該当で正しく reject。
- app_projection: checksum=56（interp 一致）、ops/ms 362-380 → **470-490（約+28%）**。
- 全決定的カーネル checksum が interp と一致（sched_* の timing 依存を除く）。
- `xcheck.py build-llvm/xyo`: **45/45 PASS**（lower_llvm の fill lowering 正しい）。
- LLVM backend でも app_projection checksum=56・ops/ms 731-753 で正常動作。

### ctest 失敗の切り分け（全て私の回帰ではない）
`build/` は `XYO_JIT_BACKEND=native` で LLVM frontend を含まない
（nm で tryEmitScript=0）。ctest の differential テスト群は LLVM 前提の
機能（XYO_MLIR emit trace / XYO_JIT_IF_PHI stats / for_each i32 /
compilation tier）を native binary に要求するため失敗する。失敗した
全テストで `replaceitemoflist`=0 を確認 — fill パターンを一切使わず、
私の変更経路（control_repeat + change + replaceitemoflist）に非該当。
- xyo-mlir-frontend: native build に LLVM 無し（xcheck を build-llvm で
  回すと 45/45）。
- jit-if-phi/osr/async-compile 等: LLVM JIT opt stats を要求。
- jit-induction-ranges/foreach-i32/ssa-scheduler: control_for_each 系。
- jit-lazy-integration: tier 'lazy' assertion（コンパイル方針）。

### 残課題
- fill が効くのは現状 app_projection のみ（他カーネルに該当パターン無し）。
- value が文字列 "0" のため memset 不発。数値 0 fill を持つカーネルが
  あれば memset で更に高速化する余地（ただし格納型を変えると parity リスク）。
- Applications カテゴリ全体への寄与は projection のみ。他の負け
  （life/raycast/brainfuck/ast）は別要因。

## clean bench 計測 + sched_threads native バグ発見 (15:30)

`XYO_BIN=build/xyo bun run bench --runtime xyo-cpp,mistwarp --suite performance
--runs 3 --no-variants`（hotspot variant、median of 3）でカテゴリ比を計測:

| category | xyo/mistwarp | 判定 |
|---|---|---|
| Lists | 135964/92616 = **1.47x** | WIN |
| Algorithms | 118673/169953 = **0.70x** | lose |
| Applications | 8400/11033 = **0.76x** | lose |
| Scheduler | 901.4/2299 = **0.39x** | lose (要因は下記バグ) |

### sched_threads が native で破損（正確性バグ、fill 無関係）

- native: `total_ms=404, ops=404, ops/ms=1, chk=101`（wait は ~80ms/round で正常）
- LLVM backend: `ops/ms=23806, chk=2462582`（正常）
- interpreter (`XYO_JIT_MODE=off`): `ops/ms=2184, chk=228765`（正常）
- **chk=101 = worker 数（100 clone + 元 1）= `wait_until sc_done==101` の閾値**。
  各 worker が `until sc_stop==1 {sc_n+=1}` を **~1 回しか回さず** sc_done+=1
  して終了 → sc_n=101。LLVM では budget wait 中に worker が回り sc_n=2.4M。
- `XYO_LISTFILL=0` でも再現 → fill 無関係。working tree に他エージェントの
  xyo-cpp/src 未コミット変更も無し → **pre-existing の native backend バグ**
  （note 旧計測の 0.78x はもっと古い状態、merge 91dec87/d93762d で混入の疑い）。

### 切り分け済み（最小 fractch repro で検証）
- 単純 `wait_until <time式>`（非 warp / warp / repeat 内）は native で正常
  （waituntil_ms=100/101、rep 3 回で 303ms を確認）。
- 変数条件 `wait_until sc_hits==k_n` / `sc_done==101` / `sc_n==101` は動く
  （sched_clonechurn/fanout/waituntil は正常）。
- **根因の絞り込み**: instrument 版 repro で `sc_n_at_budget_end=0`（両 backend）。
  つまり budget `wait_until` は正常に待つが、**broadcast receiver の worker が
  budget wait 中に schedule されず sc_n を increment しない**。sc_stop=1 後の
  `wait_until sc_done` で worker が走り、sc_stop 既に 1 のため until が ~1 回
  （do-while 的）で抜け sc_done+=1 → chk=worker 数。LLVM では worker が budget
  中に走り sc_n が膨らむ。
- **native 固有の scheduler/yield 問題**: `@sched_threads` は warp →
  `emitWaitUntil` は coroFn 経路（`emitCoroSuspend`）。broadcast receiver の
  非 warp until ループが wait_until の yield 中に schedule されない疑い。
  最小 repro（20 clone）は timing が合わず native/llvm 共に sc_n=0 で再現せず
  — real は 100 clone + suite 先行 kernel の状態が必要。要 fiber/yield/
  broadcast scheduler の instrument 調査（do-not-touch ファイルは避ける）。
- **追加検証 (round 9)**: `XYO_DANGER=1`（`waitShouldYield` を強制 true にして
  wait_until を必ず yield させる）でも chk=101 のまま → **busy-poll 飢餓説は
  誤り**。global counter 入り repro では両 backend とも `w_entered=21,
  w_iters=0`（worker が sc_stop=1 後にしか handler を回らない）で一致 —
  real の native/llvm 差は broadcast receiver の schedule タイミングの繊細な
  差で、最小 repro では再現できない。worker の `until` 自体は sc_done=21 で
  完走しているので until ループの誤コンパイルではなく、**budget wait 中に
  receiver が一度も schedule されない**のが実態。LLVM では receiver が
  budget 中に走る（warp timer/isStuck の backend 差、または receiver の
  fiber vs thread 配置差）と推定。要 runtime instrument。

### scheduler カテゴリへの影響
sched_threads を除く scheduler カーネルは全て >=1（looptick 0.70 を除き
1.1〜3.0）→ **sched_threads 修正で Scheduler は ~0.39x → ~1.47x に回復**
する見込み。現状の 0.39x はこの 1 カーネルのバグによる geomean 破壊。

## 敗者カーネルのホットループ構造 (round 9 調査)

clean bench 敗者の実コードを確認。共通律速は **list header の per-access
frame-slot load + bounds + to_num**（`.item.num.i`/`.replace.i` fast path は
既に CSE+slot header+畳み込み済みで、これ以上の削減は header の
**レジスタ昇格**＝MIR schema 変更級の大規模作業が必要）。

- **algo_sort** (0.44x): bubble `repeat 99-k_i { if l_a[k_j]>l_a[k_j+1]
  {swap}; k_j+=1 }`。compare→swap で distinct index を再読（CSE は region
  境界でクリアされ不発）。swap は `k_x=l_a[k_j]; l_a[k_j]=l_a[k_j+1];
  l_a[k_j+1]=k_x` で compare と同じ 2 index を再読 — compare の値を SSA で
  生かせば 2 read/swap 削れる可能性（要 MIR で値保持）。
- **algo_sieve** (0.37x): `until k_j>5000 { l_flags[k_j]=k_g; k_j+=k_i }`
  が **stride=k_i の等差 write fill**（値 k_g、~9500 writes/sieve-iter で
  read 4999 を上回る）。現行 `analyzeListFill` は control_repeat+定数
  count+step±1+定数 ITEM のみ → **until ループ・可変 stride・可変値・
  if 内包**で対象外。`xyo_list_fill` helper は runtime stride/count を
  既に取るので、検出器を until+loop-invariant stride/value へ拡張すれば
  実現可能だが検出が複雑（nested if・data-dependent trip）。
- **algo_matmul** (0.58x): `k_acc += l_a[k_i*16+k_n+1]*l_b[k_n*16+k_j+1]`
  の inner。index は k_n に関し affine（stride 1 と 16）。`k_i*16` は
  k_n ループ不変で hoist 可能。2 read/iter × 4096 iter が律速。
- **app_life** (0.56x): neighbor-count `lf_a[(lf_y+lf_dy+12)%12*12+
  (lf_x+lf_dx+12)%12+1]` ~4600 reads/until-iter（複合 index+mod）+
  `lf_a[i]=lf_b[i]` copy 144×4。両方 list-bound。
- **app_raycast** (0.70x): ray 反復の list/変数アクセス主体。

### 次ラウンドの候補（効果順）
1. **sched_threads 修正**（scheduler 0.39→~1.47x、正確性バグ）— broadcast
   receiver が budget wait_until 中に schedule されない。runtime
   instrument（receiver の schedule 時刻・fiber vs thread 配置・isStuck
   タイミング差）が必要。do-not-touch ファイルを避ける。
2. **list header レジスタ昇格**（algo/apps 全体、最大レバー）—
   `xyo.list.ptr`/`len`/`items` を SSA 値化し hot loop で register 保持。
   MIR schema + 両 backend + invalidation が必要な大規模変更。
3. **sieve strided-fill 拡張**（algo_sieve 個別、~0.37→改善余地）—
   analyzeListFill を until+可変 stride/value へ。検出複雑・中リスク。
4. **sort compare→swap CSE**（algo_sort 個別）— compare の list read を
   swap で再利用。region 跨ぎの値保持が必要・中リスク。

## list header register promotion — LLVM 仕組みと native 移植計画 (round 10)

### LLVM が速い理由（判明）
`lower_llvm.cpp` の `ListHeader`（L511-）: 各 list に `itemsSlot`/`lenSlot`
alloca を作り、**loop scope 毎に `itemsPhi`/`lenPhi` PHI ノードを生成**
（L3213-3414 `phiHeaders`）。mem2reg+regalloc で header が loop 中
**レジスタ保持**される。`.item.num.i`/`.replace.i` は `lh->lenPhi ?
lh->lenPhi : load(lenSlot)` で PHI 優先（L5201,5278,5303）。
**適用条件**: `structMutatedLists`/`callStructMut` に無い list のみ
（L1480）— つまり add/insert/delete/clear を含まない loop で
item read/replace のみの list が対象。sort/sieve/matmul/life/raycast
の inner loop がまさにこれ。

### native の現状
`funcListHdr`（lower_native.cpp L1487）が ok/len/items を **frame slot**
にキャッシュし、`.item.num.i`/`.replace.i` が **アクセス毎に 3 load**
（ok/len/items）。`reloadFuncListHdr()` が call/yield/loop 境界で更新。
register 昇格機構は無い → LLVM の PHI 相当が無いのが 0.4-0.6x の主因。

### native 移植の現実的アプローチ
完全な PHI は大規模だが、native には既に **loop-invariant 純粋 op の
preheader hoist + LSA regalloc** がある（emitRepeat L982-1020,
emitWhile L609-616）。これを使う:

1. **新 MIR op** `xyo.list.items` / `xyo.list.len`（または複合
   `xyo.list.header`）— list.ptr から items/len を読む**純粋 op**。
   `.item.num.i`/`.replace.i` が header を operand に取る形へ変更、
   または lowering が「同 loop の hoist 済み header 値」を参照。
2. **安全性**: その list に structural op（add/insert/delete/clear/
   deleteall/fill/replace以外の構造変更）や call/yield が loop 内に
   無いことを静的検査（LLVM の structMutatedLists 相当）。
   `listHoistUnsafeOp`（lower_native_list.cpp L1138）の unsafe 集合を
   参考に、replace.i は「構造不変」として許可、add/insert/delete 系は不可。
3. **invalidation**: hoist した header は structural op/call/yield で
   stale になる → それらを含む loop では hoist しない（保守的）。
   yield を含む warp loop は 64 反復 batch 毎に spill/reload する既存
   機構（warp_yield）と整合させる。
4. **両 backend**: 新 op は LLVM lowering にも必要（shared MIR）。
   LLVM は既に PHI を持つので、新 op を「header load」として lower するか、
   既存 PHI 経路に統合。

### 期待効果
sort/sieve/matmul/life/raycast の `.item.num.i`/`.replace.i` が
frame-slot 3 load/アクセス → register 参照へ。概算 15-30% の list
アクセス高速化 → algo/apps の geomean を 0.7→0.85+ へ押し上げる
可能性。**高リスク・大規模**（MIR schema + 両 backend + invalidation）。

### 検証手順
- 新 op を含む MIR が build-llvm で xcheck 45/45（LLVM lowering 必須）
- native で algo_sort/sieve/matmul/life/raycast の ops/ms A/B
  （XYO_NATIVE_NO* 環境変数で無効化 A/B を用意）
- checksum 一致（b_chk）で correctness 確認

---

## sched_threads native correctness bug — 詳細診断（round 11-15）

### 症状
`scratch-bench` Scheduler カテゴリの `sched_threads` が native で
**chk=101**（正しくは ~1.7M）。各 worker clone の
`until sc_stop==1 { sc_n+=1 }` が budget 中ほぼ進まず、sc_stop=1 後に
各 worker が do-while で 1 回だけ回って終了する（101 workers × 1 = 101）。

### 再現（最小構成 `/tmp/w1`）
- Stage: clone W → wait_until sc_ready==1 → broadcast sc_run →
  wait_until days-budget → sc_stop=1 → wait_until sc_done==1
- W `when broadcast sc_run`: `while/until sc_stop { sc_n+=1 }` → sc_done+=1
- native: `during_budget sc_n=2 sc_done=0`（budget 中 worker が ~2 反復で停止、
  sc_stop=1 後も sc_done=0 のまま timeout）
- llvm: `sc_n=2,424,066`（正常）

### 切り分け結果（全て実測）
| 条件 | native | 判定 |
|---|---|---|
| `repeat 5000000{sc_n+=1}` in broadcast | sc_n=2.1M | **動く** |
| `while sc_n<3000000`（自分が書く変数を条件） | sc_n=1.97M | **動く** |
| `while sc_stop<1`（外部変数を条件） | sc_n=2 deadlock | **壊れる** |
| worker が `sc_stop=sc_stop+0` を loop 内で書く | sc_n=1.77M | **動く** |
| `while sc_stop<1` + Stage `wait 0.3`（timed） | sc_n=2.1M | **動く** |
| `while sc_stop<1` + Stage `wait_until days-budget` | sc_n=2 | **壊れる** |
| 2 flag-sprite で A が B の変数を while 条件に読む | 正常 | **動く** |
| interp (XYO_JIT_DISABLE=1) | sc_n=356K | **動く** |
| XYO_NATIVE_CORO=0/1, XYO_PAR=0, XYO_JIT_MEGA=0, XYO_EVENT_SCHED=0, XYO_FIBER_CHAIN=0, 全 lowering flag | sc_n=2 | **全て壊れる** |

### 確定した事実
1. **broadcast receiver (`when broadcast`) 特有**。`when flag` sprite の
   while/until が他スレッド変数を条件に読んでも正常。broadcast receiver のみ壊れる。
2. **post-pipeline MIR は正しい**（XYO_NATIVE_DUMP 確認）。while は
   sc_n/sc_stop を value+f64 の 4 block-arg で loop-carried 運搬し、
   body で毎反復 `getvar sc_stop` を再読して `xyo.yield` で back-edge へ渡す。
   invariant 解析・hoist も正しく作用（getvar は pureHoistable 外で hoist されない）。
3. **worker は resume されている**。XYO_STEP_DBG 計測で broadcast handler の
   jitStepThread が **~500,000 回呼ばれる**のに sc_n=2 のまま
   → **resume は呼ばれるが while body（sc_n+=1）を実行しない**。
   status=RUNNING, compiled=1, jit=1, coro=0（coroutine handle 無し=fiber 経路）。
4. **fiber/coroutine 両経路で同じ症状**（XYO_NATIVE_CORO=0/1 共に sc_n=2）。
   suspend 機構ではなく、broadcast receiver の compiled 形態か
   fiber resume が loop body を skip する codegen bug。

### 未解決の核心
broadcast receiver の compiled script が `when flag` と異なる形で
lower され、while/until の yield→resume が body を skip する。
`xyo_native_2`（broadcast handler）の生成コードを objdump したが
シンボル無しで yield/resume 地点の特定は未了。

### 影響
- Scheduler カテゴリ 0.39×（sched_threads が主因、他を除くと ~1.47×）
- **正しさ bug**（deadlock 相当）なので performance 以前に修正が必要
- broadcast receiver + while/until + 外部変数条件 という組み合わせは
  実プロジェクトでも起こり得る

### 次の調査方向
- broadcast receiver の compiled entry が flag hat と異なる prologue/
  wrapper を持つか（`when broadcast` の codegen 経路を調査）
- fiber->resume() が while の back-edge で body を skip する条件
  （emitWhile の condBB/bodyBB 構造と fiber yield 位置の関係）
- `xyo.while` を broadcast receiver で `xyo.repeat` 相当に lowering
  できないか（before/after を peel して repeat 化）

---

## 追記（同日・さらに絞り込み）— 前節の「broadcast receiver 特有」は**誤り**

前節の結論を訂正する。**broadcast でも `when flag` でも同じく壊れる**。
最小再現 `/tmp/wu.sb3`: Stage `when flag{ until/while sc_stop==0 {sc_n+=1} }`
+ 別 sprite `wait 0.3; sc_stop=1`。native sc_n=2、llvm ~1.6M、interp ~539K。

### 確定したトリガ条件（全て実測）
- **exit 条件が「他スレッドが書く外部変数のみ」**（`while sc_stop==0` /
  `until sc_stop==1`）で、かつ **i32 昇格カウンタが exit 条件に無い**
  （body で `sc_n+=1` するだけの loop-local 蓄積）→ **壊れる**。
- 動くもの: 純粋 i32 カウンタ `while i<N{i+=1}`、i32 カウンタを条件に含む
  `while i<N && sc_stop==0`、body で外部変数を読む `while i<N{i+=1;sc_n=sc_stop}`、
  float カウンタ `sc_n+=1.5`（f64 運搬）、warp proc、`repeat N{...}`。
- **XYO_MLIR_NOINT=1 でも JIT は失敗**（sc_n=1）→ 整数昇格だけが原因ではない。
  interp（XYO_JIT_DISABLE=1）は正しい 539K。

### 計測で分かったこと
- **yield は毎反復呼ばれる**（XYO_YIELD_DBG で ~120 万回/0.3s、
  jitStepThread も ~120 万回）。つまり loop_yield には到達するのに
  body の `sc_n+=1` が累積しない → **resume が body を skip するか、
  運搬 i32/value phi が更新されない**。
- MIR（XYO_NATIVE_DUMP, post-pipeline）は**正しい**: while は
  sc_n(value+i32)・sc_stop(value+f64) を 4 block-arg で運搬し、body で
  `setvar sc_n → loop_yield → getvar sc_n → to_int → getvar sc_stop → yield`
  の back-edge。LLVM backend は同じ MIR で正しく動く → **native lowering 固有**。
- 除外済み: phi pin（NOPIN で不変）、varFw 転送（NOVFW で不変）、
  LSA/gprAlloc/xmmAlloc（NOLSA/NOGPR/NOXMM で不変）、fiber/coroutine
  （CORO=0/1 両方失敗）、全 lowering flag、commit 132182a（native 差分は
  修正のみ・MIR は LLVM と共通で正しい）。

### 残る核心（未解決）
body の `sc_n+=1`（add.i→from_int→setvar→[yield]→getvar→to_int→運搬）が
値として停滞する。pin/varFw/LSA を全て外しても再現するため、
**edgeCopyPhis の i32/value phi スロット更新か、yield 前後の
phi spill/reload 経路**に残る bug と推定。emitWhile の cond→body /
body→cond 両方向の edge copy と emitLoopYield の resume 復帰位置を
要精査。

### 影響（変わらず）
- Scheduler 0.39×（sched_threads chk=101 が主因、除くと ~1.47×）
- **正しさ bug**（broadcast receiver + while/until + 外部変数 exit +
  loop-local i32 蓄積）。実プロジェクトの spawn/broadcast ワークロードで
  起こり得る。修正が performance 以前に必要。

---

## sched_threads native correctness bug — **修正完了**（round 16）

### 根本原因（gdb で確定）
resident f64 phi 最適化の **spill/reload が phi 更新値と SSA スロットを共有**
していたため、phi 更新値の書込みと back-edge reload の間に挟まる call が
その値を stale な xmm で上書きしていた。

具体的には `until sc_stop==1 { sc_n+=1 }` で:
1. back-edge が `to_num(sc_n)` の結果を SSA スロット `[rbp-0xa8]`(slot-168)
   へ書く（`aliasWhileBackedgeSlots` で phi と back-edge source がスロット共有）
2. 続く `sc_stop` の `to_num` が slow path を取り `xaSpillResident` が
   resident phi の xmm15 を **同じ slot-168** へ spill → pending な
   phi 更新値(1000000)を stale な xmm15(=0)で上書き
3. `xaReloadAll` が slot-168(=0)を読み xmm15=0 に
4. back-edge reload も slot-168(=0)を読む → xmm15 が永遠に 0
   → `add.f` が常に `0+1000000=1000000` → sc_n が初回値で停滞

### 修正
resident phi の **call/coro-suspend 前 spill と後 reload を専用 spill
スロットへ分離**（`xaResSpill`/`xaResSpillSlot`、xmm ごとに 1 slot）。
SSA スロットは phi edge copy 専用に残す。

- `xaSpillResident(bool toSpillSlot)`: `true`(call/coro suspend)→専用
  spill slot、`false`(ループ出口 writeback)→従来どおり SSA slot
  （exit edge copy が読む結果値を確定させるため SSA slot が必須）。
- `xaReloadAll`: resident phi は spill と同じ専用 slot から復元
  （SSA slot は次反復の phi 更新値を保持しており、ここで読むと早期に
  読んでしまう）。
- spill slot は emitWhile の resident 割当と同じ地点で eager 確保
  （probe pass と実 emit で同じスロット配置にするため）。
- call site: `callSym`/`emitCoroSuspend` は `xaSpillResident(true)`、
  ループ出口は `xaSpillResident()`(=false)。

### 検証
- repro `/tmp/wu.sb3`: sc_n が ~906K-975K increments に正常増加
  （修正前は 1000000 で停滞）。`XYO_NATIVE_NORES=1` fallback も正常。
- 実 `sched_threads`: checksum **1744674**（~1.7M、期待値と一致）。
  ops 6.85M / 17043 ops/ms（MistWarp 26488 → 0.64×、ただしカテゴリは
  他カーネルが勝つため geomean ~1.5× で WINNING 圏）。
- execute fixtures **115/116**（`control-stop-all-leaks` は LLVM/interp
  でも失敗する既存問題で無関係）。xcheck **45/45**。

### 変更ファイル
- `lower_native_internal.hpp`: `xaResSpill`/`xaResSpillSlot` 追加、
  `xaSpillResident(bool)`、`xaReloadAll` の resident 分岐、callSym を true 化
- `lower_native_control.cpp`: emitWhile で spill slot eager 確保
  （`XYO_NATIVE_NORES` escape hatch は残置、`XYO_NATIVE_RESDBG` は除去）
- `lower_native_yield.cpp`: emitCoroSuspend を `xaSpillResident(true)` 化

## Algorithms カテゴリ調査（round 14、実装は未着手）

カテゴリ geomean（native/mistwarp）: **Lists 1.787× WIN / Scheduler 1.644× WIN /
Applications 0.937× / Algorithms 0.811×**。残る負けは Algorithms のみ。
負けカーネル: algo_sieve 0.44 / algo_sort 0.50 / algo_matmul 0.66 / algo_primes 0.74
（algo_fib 2.15 / algo_ack 1.24 は勝ち）。全て `warp` proc のネスト repeat/until
でリスト読み書きがホット。

### 確認済み（既に最適化されているもの・quick win 無し）
- **i32 昇格は機能**: MIR に `mul.i`/`add.i`/`to_int`/`from_int` が出る
  （`k_i*16+k_n+1` 等の index 算術は純整数列）。
- **list fast path 実装済み**: `.item.i`/`.item.num.i`/`.replace.i` が
  bounds check `(uint32)(idx-1)<len` + 直接 `items[]` アクセス。
- **list header hoist 済み**: `listHdrFor`/`funcListHdr` が items/len/ok を
  frame slot にキャッシュ（`reloadFuncListHdr`）。`list.ptr` は
  `directListPtr` 消費時は emit なしで無料。
- **`xyo.cmp.guarded` fast path**: `cmpFromIntFuse`/`cmpIntLenFuse`/
  letterEq fuse + ucomisd。sieve `!=`/sort `>` はこれを通る。
- **`.item.num.i` 融合 pass あり**（`fuseNumericListToNum`/`promoteNumericArith`、
  dialect_passes.cpp）だが **`list.ptr` の `numeric` 属性が必要**。

### numeric-list 解析が algo リストをカバーしない（重要な発見）
- `XYO_MLIR_NUMDBG=1` で numeric マークは **pr_ea/pr_eb/pr_vy/pr_vx/pr_vz の
  5 個のみ**（app_projection）。`l_a`/`l_b`/`l_c`/`l_flags` は**非 numeric**。
- 原因候補: algo リストは `replaceitemoflist` で `itemoflist`/変数
  （k_x/k_g/k_acc）を書く。これらが `numericVars`/`numericLists` に入る必要が
  あるが fixpoint が収束していない可能性。`frontend_analysis.cpp` は
  **編集不可**（他エージェントも変更中）。
- ただし **`.num.i` 融合はこのパターンでは効かない**: bubble sort の
  `cmp.guarded` は boxed value と f64 の両方を必要とし `.item.i` は
  `uses==2`（to_num + cmp.guarded）→ `uses==1` の融合条件を満たさない。

### 根本的な差（LLVM vs native）
LLVM backend は `flatListStore_`+`pushLoopScope` で list header を
**alloca→mem2reg でレジスタ昇格**（`XYO_MLIR_LISTHDR`）。native は header を
**frame slot（メモリ）にキャッシュ**するだけで、アクセス毎に len/items を
slot からロードする。matmul で 1 反復 2 リスト読み → 4 回の余分な slot ロード。
これが LLVM の本質的優位（bounds check 除去・冗長 load 除去も含む）。

### 次の候補（大掛かり・未着手）
1. **list-header レジスタ昇格**（解析済み・計画 0661a64）: call-free の
   warp ループで items/len を gprAlloc/xmmAlloc のレジスタへ。新規 MIR op
   `xyo.list.items`/`xyo.list.len` + 両 backend lowering が必要。
2. **numeric-list 解析の MIR 側再実装**: dialect_passes.cpp（編集可）で
   MIR op から独自に numeric/intvalued を推論し list.ptr attr を付与。
   `intvalued` なら NaN heal も省略可。ただし利得は限定的の見込み。
3. **bounds check 除去**: index 範囲が証明できるループで `(idx-1)<len` を
   畳む。データフロー解析が必要で複雑。

## Algorithms — 実装アプローチ精緻化 (round 16)

### intvalued/numeric attr は LLVM の優位ではない（確認）
`lower_llvm.cpp` L5329-5336: `skipNan=false` 固定 — **intvalued の
NaN→0 省略は LLVM でも無効化済み**（host/runtime mutation で非安全、
Scratch の数値 coercion として NaN heal は必須）。`numeric`/`intvalued`
attr は LLVM lowering で読まれるが速度には寄与しない。native が読ま
ないのは問題ではない。**結論: attr 系の小改善は全て非該当。**

### LLVM の真の優位 = list-header PHI（再確認）
`lower_llvm.cpp` L5303-5307: `lh->itemsPhi ? itemsPhi : load(itemsSlot)`。
`flatListStore_`+`pushLoopScope`+mem2reg で items/len が loop 中
**レジスタ保持**。native は frame slot のまま → アクセス毎に len/items
を slot load。これが 0.44-0.74x の主因で、他に小さな差は無い。

### 精緻化した実装設計（`.h` variant 方式）
元計画（0661a64）の「header を operand に取る op」案を具体化:

**新規 MIR op（4種）**:
- `xyo.list.items(ptr)` → items ポインタ（i64 SSA 値）
- `xyo.list.len(ptr)` → len（i32 SSA 値）※ `xyo.list.length` が既存だが
  boxed Value を返すので i32 生値が欲しければ新設も可
- `xyo.list.item.h(ptr, idx, items_v, len_v)` — header を operand に取る
  読み variant（`.item.i`/`.item.num.i` 相当）
- `xyo.list.replace.h(ptr, idx, val, items_v, len_v)` — 同上の書き

**MIR pass（dialect_passes.cpp、編集可）**:
1. call-free（`xyoLoopHasHotCall` 相当の MIR 版）かつ warp の loop を検出
2. loop 内の `.item.i`/`.item.num.i`/`.replace.i`/`.replace` を list.ptr
   ごとに集計し、最頻出 list を選ぶ
3. その list に structural op（add/insert/delete/clear/deleteall/fill）
   や call/yield が loop 内に無いことを確認（LLVM の structMutatedLists
   相当）
4. preheader に `items_v=xyo.list.items(ptr)` `len_v=xyo.list.len(ptr)`
   を emit（loop-invariant 純粋 load → LSA/gprAlloc が自動で register 化）
5. 対象 op を `.h` variant へ rewrite（items_v/len_v を operand 追加）

**native lowering（lower_native_list.cpp）**:
- `xyo.list.items`/`len`: Variable*→SList*→items/len を load（SSA 値）
- `.h` variant: operand[2]=items_v, operand[3]=len_v を gprAlloc/LSA の
  register から直接使い、bounds check + items[idx-1] load のみ emit
  （slot load を完全に省略）

**LLVM lowering（lower_llvm.cpp）**:
- `.h` variant は既存 `.item.i`/`.num.i`/`.replace.i` と同じ lowering
  （items_v/len_v operand は無視 or PHI に統合）。LLVM は既に速いので
  正しさだけ担保すればよい。

**backend 波及の回避**: `runStandardPipeline` は backend 非依存で
native/llvm/aot/wasm 全てが使う。新 op を出す pass を **native JIT のみ**
で有効化するには Module に backend フラグを足すか、pass を backend_native
側で別途呼ぶ。あるいは全 backend に `.h` lowering を書く（LLVM は既存
流用、aot/wasm は未対応なら emit しないよう pass を gate）。

**期待効果**: sort/sieve/matmul/life/raycast の list アクセスで
frame-slot 2-3 load/回 → register 参照。概算 list アクセス 15-30% 高速化
→ algo geomean 0.81→0.9+ の可能性。

**リスク**: 大規模（~500行、3ファイル+）。共有ツリーで段階的に。
検証: xcheck 45/45（LLVM lowering 必須）+ algo checksum + A/B 計測。

## 実装の具体的技術詳細 (round 17)

### algo read の実 op 分布（MIR dump 集計）
`xyo_native_0_p46-p49`（algo 系）が支配的に使うのは **`xyo.list.item.i`
（boxed read）** で `.item.num.i` は少数。read は `.item.i`→`to_num`→
`cmp.guarded` パターン。→ 最適化対象は **`.item.h`（boxed read with
header operands）** が主。`.num.i`/`.replace.i` も同様に `.h` 化。

### 既存機構で自動化できる部分（重要）
- **`collectListHoistOps`**（lower_native_list.cpp L1153）: 既に
  「loop 本体に unsafe op（`listHoistUnsafeOp`: add/replace/insert/
  delete/deleteall/fill/call/compat/wait/stop/parfor/matpow）が無い」
  ことを検査し、不変 list op（現状 contains/itemnum のみ）を preheader
  へ hoist する。**header 昇格の安全性検査はこれを再利用できる**。
- **emitRepeat invariant hoisting**（control.cpp L993-）: loop-invariant
  な純粋 op を preheader へ移し、結果は SSA 値 → **LSA/gprAlloc が
  自動で register 化**。`xyo.list.items`/`len` を純粋 op として emit
  すれば、この機構がそのまま header を register 化する。
- **`eraseLoopHoistedAllocs`**（L1201）: hoist 済み op の結果を
  xmmAlloc/gprAlloc/lsaGpr/lsaXmm から消す — .h variant でも同様に必要。

### Type 表現
- `xyo.list.items(ptr)` → `Type::ptr()`（items ポインタ、GPR 保持）
- `xyo.list.len(ptr)` → `Type::i32()`（len、GPR 保持）
- `.h` variant は `operands[2]=items_v`, `operands[3]=len_v` を追加。

### lowering での値読み出し
- items_v/len_v は SSA 値 → `gprAllocOf`/`lsaGprOf`/`ldI` で register へ。
  loop-invariant なので LSA が register 割当（slot 無し）。
- `.item.h` lowering: operands[2]→items reg、operands[3]→len reg を使い、
  bounds check `(u32)(idx-1)<len` + `items[idx-1]` load のみ emit
  （itemsSlot/lenSlot の slot load を完全省略）。

### backend 波及の扱い
- LLVM: `.h` variant を base op と同じ lowering にし、items_v/len_v
  operand を参照しない → dead → LLVM DCE が items/len op を除去 →
  LLVM は従来の PHI 機構のまま（正しさのみ担保、速度は既に速い）。
- aot/wasm: 同様に base lowering 流用 or pass を native JIT のみに gate
  （`XYO_JIT_BACKEND` 環境変数 or Module backend フラグ）。

### 実装ステップ（各段階で build 可能・検証可能に）
1. native lowering に `xyo.list.items`/`len`/`*.h` を追加（未使用 op、
   挙動不変 → build+xcheck 安全）
2. LLVM lowering に同 op の fallback 追加（base 流用）
3. dialect_passes.cpp に MIR pass 追加（env gate 既定 OFF）
4. native で gate ON → A/B 計測 → xcheck/fixtures/algo checksum 検証

---

## Round 18: list-header 昇格の yield 無効化を発見 — SSA 設計は warp で不正

### 実施したこと
- `xyo.list.header(ptr)→[i64 items,i64 len]` と `xyo.list.item.h`
  (boxed read with header operands) の **native lowering を実装・build
  成功**（lower_native_list.cpp、+62行、dormant — emit する pass 無し）。
  header-load ロジック（loadListData→items/len 抽出）は再利用可能。

### 致命的な設計上の誤りを発見（重要）
上記「loop-invariant hoisting で preheader へ SSA 値として hoist」は
**warp loop では不正**:
- `emitWarpYield`（lower_native_yield.cpp L221）は loop back-edge の
  counter ベース op で、64 反復毎に `xyo_yield` handoff → **handoff 経路
  L389 で `reloadFuncListHdr()` が呼ばれ slot header を再読込**。
- handoff 中に他スレッドが共有 list を変更し得るため、items/len は
  batch(64反復)毎に変わり得る。SSA 値は immutable で reload 不可 →
  preheader hoist した header は最初の yield 後に **stale → 誤読/クラッシュ**。
- loop 内配置は毎反復 reload で利得ゼロ。yield-free loop は稀。

### 正しい方向（次ラウンド以降）
- **register 予約 + batch 毎 reload**: `reloadFuncListHdr` を拡張して
  items/len を予約 register にも書き、fast path が slot でなく register
  を読む。reload 点は既存と同じ（yield/call/loop 境界）で正しい。
- 難点: 空き register が無い（rbx=ctx,rbp=frame,rsp,r12-15=pin/gpr pool,
  rsi/rdi/r8/r9=gpr pool 全て使用中）。pool から 2 本予約すると SSA
  spill 増 → **register pressure とのトレードオフで効果不確実**。
- xmm6-15(callee-saved)も xa/LSA f64 pool が使用。

### 現実的な評価（ROI 再考）
- Algorithms の負けカーネルは list-heavy（sieve 0.44/sort 0.50/
  matmul 0.66/primes 0.74）。fib/ack（list 無し）は 2.15/1.24 で勝ち
  → **list アクセス overhead が主因**で確定。
- しかし header slot load は `.item.i` fast path ~8命令中 2命令(~25%)。
  全除去しても ~15-20% 改善 → sieve 0.44→~0.55 程度で **まだ負け**。
- LLVM の優位は header register 化だけでなく **bounds-check 除去・
  冗長 load 除去・dataflow 最適化の積み重ね**。header 昇格単独では
  Algorithms のギャップ(1.4-2.3×必要)を埋められない可能性が高い。
- **結論**: header 昇格は必要だが十分でない。複数の最適化の組合せか、
  別の高レバレッジ手法（例: numericOnly 証明の強化で to_num/cmp 経路
  を短絡、等）の検討が要る。frontend_analysis.cpp は OFF-LIMITS。

### 状態
- lowering は dormant で保持（正しい・再利用可能・害なし）。
- goal は active のまま。Algorithms は依然唯一の明確な loser。

## Round 19 — register 予約の実現可能性を計測で否定 + 全経路の網羅的確認

### NOGPR/NOLSA A/B（algo kernel ops/ms、baseline→変化）
| kernel | base | NOLSA=1 | NOGPR=1 |
|---|---|---|---|
| algo_sort | 147757 | 146687 (-0.7%) | 135071 **(-8.6%)** |
| algo_sieve | 113960 | 116485 (+2.2%) | 109555 (-3.9%) |
| algo_matmul | 176331 | 184685 (+4.7%) | 172559 (-2.1%) |
| algo_primes | 43974 | 40966 (-6.8%) | 42702 (-2.9%) |

- **NOGPR=1（gprAlloc の phi register promotion を無効化）で algo が
  軒並み低下** → r12-14 は既に phi 昇格で**生産的に使用中**。header に
  2 本予約すればこの利益を失い spill 増で **regression 確実**。
  → register 予約 header 昇格は理論だけでなく**計測で否定**。
- NOLSA はほぼ中立（matmul +4.7% は単発 noise の可能性）。LSA は
  これら kernel の律速でない。

### rtprof 実測（perf sb3）
- `loopy 50669ms` が JIT loop の実計算、`list` helper は僅か 1028ms
  → **fast path が hot code で既に使われている**ことを実証。
- yield 105161ms は協調 scheduling の amortized overhead（fiber switch
  ~11ns ではなく batch handoff + 待機を含む）。

### mathop/mod も最適化済みと確認
- `xyo.mathop`: abs/floor/ceil/sqrt は roundsd/andpd inline、
  log/exp/pow10 はテーブル fast path。sin/cos は外側ループで amortized。
- `xyo.mod.i` 定数除数: magic-number mulhi / and / subk-cmov / idiv の
  多段 fast path（app_life の `%12` も対応済み、コメント明記）。
- `cmp.guarded`: letterEq/intLen/fromInt fusion 完備。

### app_raycast 解析
- DDA `until rc_hit` で `rc_map` list read（list-bound）+ f64 div
  （`1/rc_rdx`,`200/rc_dist`、精度リスクで最適化困難）+ floor(inline済)。
  app_life も 12×12 grid の neighbor read で list-bound。**Applications
  の loser も algo と同じ根本問題**。

### 最終結論（tractable な最適化は尽きた）
負け kernel は全て list-access + fp-arith bound。fast path は tight、
register は phi promotion で最適使用中、fusion/mod/mathop/cmp は
最適化済み。残る LLVM/V8 との差は **bounds-check 除去・冗長 load 除去・
dataflow 最適化・本格 register allocation** の積み重ねで、実質
「手組み lowering → 本格 optimizer」への作り替えが必要。
**単一〜数個の最適化では届かない**ことが計測付きで確定。

### 状態
- commit `9e61606`（dormant lowering）+ 本 doc。binary 健全。
- Lists 1.787× / Scheduler 1.644× WIN、Applications 0.937×、
  Algorithms 0.811×（元 1.90× gap から大幅改善したが未勝利）。
- goal active。Algorithms を勝つには本格 optimizer 規模の投資が必要。

## Round 21 — 最内ループでのリストヘッダー昇格を実装

**Round 19 の「予約で regression 確実」は撤回。** NOGPR は非 phi の割り当てを外す比較で、特定ループに限定した予約の効果を測っていない。さらに関数内に初期化の add/delete があれば、そのリストは関数単位キャッシュの対象外。最内ループだけに限定するとヘッダーのロード以外に null/extra 検査も反復外へ移せる。

- warp の非チャンク最内 repeat/while に限り、対象アクセス数の多い 1 リストの items/len を r14/r13 に置く。pinRegInUse を介し pin、LSA、GPR 割り当てから除外。構造変更（別名の可能性がある別リストを含む）や未知の呼び出しを含むループは対象外。
- 64 回ごとの検査自体は handoff ではない。実際の handoff から戻る 2 経路で再読込する。null/extra は長さゼロにして helper に戻す。x86-64 非 Windows の native JIT が既定 ON、XYO_NATIVE_LOOPHDR=0 で無効、XYO_NATIVE_LOOPHDR_TRACE=1 で生成箇所を表示。
- scratch-bench の Lists/Algorithms/Applications のみを呼ぶ一時コピー、同じ native eager バイナリを CPU 4 に固定し 011001 と 100110 の順で実行。各 6 回の **ops_per_ms** 中央値（best ではない）。ops は b_chunks × カーネル固有の定数であり MIR 命令数ではない。以前の fusion 実験での「命令数減少による計測上の低下」という説明も撤回する。

| kernel | OFF | ON | ON/OFF |
|---|---:|---:|---:|
| list_read | 297712 | 365439 | 1.227 |
| algo_sort | 137854 | 163903 | 1.189 |
| algo_sieve | 113244 | 129497 | 1.144 |
| algo_matmul | 172674 | 200587 | 1.162 |
| app_life | 9612 | 10953 | 1.139 |
| app_raycast | 10839 | 10644 | 0.982 |

各カーネル比の幾何平均は Lists 1.083、Algorithms 1.102、Applications 1.043。対象外コードにも変動があるため全差を昇格の効果とは断定しない。16 カーネルの checksum は 12 回すべて一致。MistWarp 比とは別の測定。

別途、3 億回の warp 読み取り中に別 hat でリストを空にする実験（XYO_NATIVE_NOCHUNK=1、XYO_PAR=0）。加算回数は OFF 241598784、ON 232799040、いずれも 0 と 3 億の間。クリア後に元の要素を加算し続けないことを確認。通常の xcheck には初期化後の範囲外を含む読み書きケースを追加（結果 15）。
