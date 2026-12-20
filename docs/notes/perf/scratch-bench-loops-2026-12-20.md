# scratch-bench loops 最適化（daysSince2000 ゲート / 共有時計 / MLIR 昇格）

日付: 2026-12-20

## 対象

`scratch-bench/performance/project` の `loops` カテゴリ 7 カーネル
(`loops_empty` / `_repeat` / `_until` / `_while` / `_foreach` / `_nested` / `_ifelse`)。
各カーネルは `until (daysSince2000() - b_t0) * 86400000 >= b_budget { <内側>; b_n += 1 }`
を 100ms × 7 ラウンド（最初の 1 ラウンドは集計外）実行し、`ops = b_chunks * opc`
を `total_ms` で割る。内側 `repeat 20000 { k_acc += 1 }` 等は matpow/定数畳み込みで
ゼロコストになるため、実質的な律速は **外側 until 1 反復のコスト** である。

計測: `XYO_JIT_MODE=hotspot ./build/xyo run loops.sb3 --fps 30 --print-list output`
（native バックエンド既定、mega プリセット＝MLIR frontend）。

## 変更

1. **`rt::daysSince2000()` を TSC ゲート化（`runtime_helpers.hpp` の inline）**
   - 従来 `std::chrono::system_clock` で毎回 ~20ns。
   - x86 は invariant TSC で ~50µs ゲートし、ゲート内はキャッシュした ms 値を返す
     （ms 量子化後は境界跨ぎ ±50µs のみ）。周波数は初回 5ms で校正。
   - 状態は inline 変数（`g_daysGateCycles` / `g_daysLastTsc` / `g_daysCachedBits`）
     にして JIT 生成コードから直接参照できるようにした。
   - 非 x86 は従来の chrono 実装。
   - `gen` 側にも `movq`/`rdtsc` を持つ `daysSince2000` インライン lowering を追加
     （native: `lower_native_string.cpp`。AOT は絶対アドレス再配置があるため helper）。

2. **共有ウォールクロック（`WarpClockWatchdog` の `sampledUnixDaysBits`）を既定 ON**
   - 既存の watchdog（`XYO_JIT_WARP_CLOCK`、既定 ON）は 1ms ごとに
     `sampledUnixDaysBits`（NaN-box 済み days）を更新している。
     `XYO_JIT_DAYS_SHARED_CLOCK` を既定 ON にし、JIT の `days2000` lowering は
     `ctx->sampledUnixDaysBits` が非 null なら 1 ロードで返す（null なら
     TSC ゲート経路）。`=0` で従来同期時計へ戻せる。`XYO_PROF` 時は従来どおり。
   - LLVM バックエンド（MLIR `lower_llvm.cpp`）にも同じ経路を実装。

3. **MLIR ループ昇格で `xyo.days2000` を許可（`mlir/passes.cpp`）**
   - `promotableLeaf` に `xyo.days2000` を追加。これが無いと `until` の条件ブロックが
     `scanBlock` に丸ごと拒否され、外側ループの変数昇格が一切起きなかった。
   - 昇格後、条件の `(days - b_t0) * 86400000` は `.f` 演算になり、Value タグ検査が消える。
   - `xyo.days2000.f64` を新設（pass が f64 影として生成、native/LLVM/wasm で lowering）。
   - 数値解析の強化: `f64IsFinite(to_num(days2000))` / `f64IsNonNan(mul.f finite非零const)`
     により不要な NaN heal を除去。`xyo.days2000(.f64)` は `isPure` に追加（CSE は不可）。

4. **空 repeat の扱い**
   - `emptyRepeatQuantumCap()`（既定 4M、`XYO_EMPTY_Q`）を `layq.hpp` に置き、
     Adaptive モードの空 repeat は残量子に収まる回数なら chunk 境界を跨がない
     ＝ 元々検査が走らないので、helper 呼出しを省いて `yieldCheckN` だけ進める
     inline fast path を native lowering に追加。
   - **バグ修正**: 空 repeat の回数は Scratch どおり `jsRound` 後に負/0 を 0 回とする
     （従来 `static_cast<uint64_t>(double)` だったため `repeat -5 {}` が
     巨大回転になり事実上ハングしていた。LLVM 経路も同様）。
   - 昇格ループ内の空 repeat は、回数がコンパイル時整数定数のときに限り pass が
     `trips` 属性を焼き込み、lowering は yield しない `yieldCheckN += trips` に落とす
     （stop/stuck 検査はエンクロージングループの `loop_yield`/`warp_yield` が 64 反復
     ごとに担う）。動的回数は従来どおり helper（yield し得るため昇格対象外）。

5. **`xyo.to_num(xyo.days2000)` / `xyo.to_num(xyo.from_int)` の fused bitcast**
   - `lower_native.cpp` で `to_num(days2000)` を bitcast に（days は常に有限）。

## 結果（native バックエンド、`--fps 30`）

最終計測（負荷 ~5.7、`XYO_JIT_MODE=hotspot`）:

| カーネル | 変更前 (ops/ms) | 変更後 (ops/ms) |
|---|---|---|
| loops_empty  | 381M | 21.97B |
| loops_repeat | 438M | 11.10B |
| loops_until  | 525M | 11.15B |
| loops_while  | 566M | 10.96B |
| loops_foreach| 554M | 11.11B |
| loops_nested | 468M | 10.87B |
| loops_ifelse | 217M | 4.45B |

- 幾何平均: 0.432B → **10.70B ops/ms**（**24.8×**）。
  他エージェントのビルドと同居するマシンでの計測のため、負荷により
  9.6B〜10.7B 程度に変動する（load ~8 で ~9.6B、load ~5.7 で 10.7B）。
- チェックサムは全カーネル従来と一致。
- LLVM バックエンド（`build-llvm`）でも同様に `loops_empty` 18.8B、他 8.9–9.2B、
  `loops_ifelse` 3.6B（load の高い時間帯の計測）。

## 知見 / 限界

- 外側 until は毎反復 `daysSince2000()` を評価する。共有サンプル（1 ロード）+
  `.f` 演算にしても 1 反復 ~1.8ns が床で、これは `b_n` の更新・ループ制御・
  条件評価の連鎖でほぼ決まる。10B を安定して超えるには更なるレジスタ割付
  （ループ運搬 f64 の xmm/GPR 常駐、body ブロック引数の pin など）が必要。
- 試して**撤回**したもの:
  - `days2000` を `opHasHotCall` から外して xa（xmm 割付）を有効化 → repeat が
    7.4B→8.9B 相当で悪化（write-through の store/reload 増）。
  - `pinPriority(f64)=1` で f64 ループ変数を GPR pin → ホットパスに backedge の
    mov が増えるだけで実測改善なし（負荷ノイズと判明、撤回）。
- 計測は他エージェントとの共有ビルドディレクトリで行ったため、ninja の
  同時実行でリンクが失敗することがあった（時間をおいて再実行で回復）。

## 検証

- `./build/tests/xyo-tests`: 全チェック 0 failures（exit 0）。
- execute フィクスチャ: 115/116（`control-stop-all-leaks.sb2` は変更前からの
  既知失敗）、assertions 326 pass / 0 fail。
- loops 7 カーネルのチェックサム一致（40000 / 20000 / 20000 / 20000 /
  200010000 / 19600 / 16001）。
- 空 repeat エッジ（`repeat -5/0/0.5/2.7/40000/10000000 {}`）を JIT / interp /
  `XYO_JIT_DAYS_SHARED_CLOCK=0` の 3 経路で同一結果・ハングなしを確認。
