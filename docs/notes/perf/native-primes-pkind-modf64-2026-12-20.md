# primes の mod.f64 / 'p'-kind 根本原因（native JIT 診断）

日付: 2026-12-20

## 対象

scratch-bench `algo_primes`（trial division 1..600、`until k_j*k_j>k_i||k_n==0 {k_j+=1; if k_i%k_j==0 {k_n=0}}`）。
Mistwarp ~75K ops/ms に対し xyo ~19K（約 3.9× 差、目標カテゴリ Algorithms の最大ギャップ）。

## 診断（逆アセンブル + INTDBG で実証）

`XYO_NATIVE_DISASM=<prefix>` で生成コードをダンプし `objdump -D -b binary -m i386:x86-64 -M intel` で解析。

1. **`k_i % k_j` が `.mod.i` でなく generic `xyo.mod`（f64）経路を使う**
   - `emitModIntRuntime`（`lower_native_internal.hpp`）: cvtsi2sd + roundsd 整数検証 + 2^53 範囲検査 + cvttsd2si + cqo/idiv(64bit) + 符号調整 ≈ **30 命令**。
   - `.mod.i`（定数除数の高速路あり、変数除数でも loadIntNorm×2 + cqo/idivReg + 符号調整 ≈ **8 命令**）なら約 4× 差。
   - 逆アセンブルで `cvtsi2sd`/`roundsd`/`cvttsd2si`/`cqo`/`idiv` を確認（0x1447-0x1456 付近）。

2. **根本原因は変数 kind が 'p'（pure-i32 でない）**
   - 'p' kind = (bits=f64, iv=i32) のペア。各変数が **2 スロット**を占め、
     ループ内で `[rbp-0x2a8]`〜`[rbp-0x2e0]` へ頻繁に spill/reload する。
   - これが mod.f64 だけでなく **ベース until 自体の 1.74× 低速**（spill オーバーヘッド）にも効く。
   - 'i' kind（純 i32・1 スロット・レジスタ常駐）へ demote できれば mod と spill の両方が改善する。

3. **なぜ 'p' になるか（numericVars=2 の理由）**
   - `set v = <数値リテラル>` は shadow 入力で `argValues.vals[inputName] = inputCached->shadowValue`
     （`model/blocks.cpp:404`）。math_number shadow の shadowValue は SB3 シリアライズ由来の
     **String "1"**（codegen.cpp コメント「Serialized Scratch numeric shadows are commonly String Values」）。
   - `frontend_analysis.cpp` の `blockNumericExpr` は math_number の `NUM.isNumber()` を要求するが、
     フィールドが String なので false → 変数は non-numeric → 'p'/'d'/'b' kind。
   - `set v = <式>`（operator_add 等のブロック）は評価されて数値を返すので numeric になる。
     リテラル（shadow）だけが文字列を格納する非対称がある。

## 修正方針（進行中）

- **p→i demotion + ran-flag**（xyo-mir `dialect_passes.cpp`、サブエージェント実装中）:
  while/until で書き込まれる 'p' 変数を、i32 iv が安全に証明できるとき 'i' へ demote。
  ループが 0 回実行される場合に備え `select(ran, from_int(iv), initBits)` で entry 値を保持。
  - 正しさは独立検証済み: 0-trip/多重/非定数 entry/入れ子 全エッジケースで期待値一致。
- これにより primes の mod が `.mod.i` 化 + 変数が i32 レジスタ常駐化する見込み。

## 残存ハードリシデュアル

- **matmul**: `k_acc += l_a[..]*l_b[..]`。SList は Value(f64) 格納なので i32 読み出しは
  結局 cvttsd2si が必要で逆効果。f64 mul/add は既に高速。律速はリスト読み
  （bounds check + Value load）の 2×/iter で、index 式の範囲証明による bounds-check 省略が必要
  （dialect_passes.cpp の大きな変更）。
- **primes ベース until**: p-demotion で改善見込みだが、完全な i32 レジスタ常駐化までは
  追加の codegen 改善が要る可能性。

## 計測・検証

- `XYO_NATIVE_DISASM=<prefix>` → `<prefix>.<entry>.bin`（パス prefix、ディレクトリではない）。
- `XYO_MLIR_INTDBG=1` で昇格解析、`XYO_MLIR_NUMDBG=1` で numericVars をダンプ。
- scratch-bench: `bun run bench --runtime xyo-cpp --suite performance --runs 1 --offline --no-variants`。
