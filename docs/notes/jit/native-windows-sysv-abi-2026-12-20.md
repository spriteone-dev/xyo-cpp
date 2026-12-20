# Windows x64 native backend: SysV 私有 ABI ブリッジ（2026-12-20, NATIVE-009）

## 設計

native JIT backend の生成コードは全プラットフォームで System V AMD64 私有 ABI
（引数 rdi/rsi/rdx/rcx/r8/r9、全 xmm caller-saved）を使う。Windows x64 のホストは
Win64 ABI なので、境界を MinGW GCC の `__attribute__((sysv_abi))` で橋渡しする:

- 生成コードから呼ばれる extern "C" helper（rt.cpp/rt_blocks.cpp 等 ~634 箇所）を
  `XYO_JIT_HELPER_ABI`（`src/jit/jit_rt_abi.hpp`）で注釈。Windows x64 native ビルド
  以外では空マクロなので Linux 等に無影響。
- 生成コードのエントリ/コルーチン/mega dispatch/parfor の関数ポインタ型にも同じ注釈
  （jit.hpp / thread.hpp / runtime.hpp / parfor_rt.cpp）。
- 注釈は最初の宣言に必要（GCC は plain→annotated の再宣言をエラーにする）。
  `extern "C" __attribute__((sysv_abi)) {` のブロック注釈は構文エラーなので
  各宣言に個別に付ける。`using X = ... __attribute__` は不可、typedef なら可。

## objdump 実測で確定した契約（Strawberry GCC 13.2）

1. ms_abi 側が sysv_abi 型経由で呼出す際、GCC は**全 xmm を call-clobbered** として
   扱い、xmm6-15 に値を残さない（全 spill→reload を確認）。
2. sysv_abi 関数は xmm6-15 を自由に scratch 使用するが、全ての呼出し側が既に
   clobber 前提なので問題にならない。
3. よって**生成コードのエントリ境界で xmm6-15 の保存は一切不要**（トランポリン不要、
   prologue 変更不要）。型注釈だけで契約が完結する。
4. fp 引数は SysV 通り xmm0-7 で正しく受け渡される。

## GCC bug target/97822（choose_baseaddr ICE）

sysv_abi 関数の prologue 生成が GCC 8 以降全バージョン（17-dev 含む）で未修正の
ICE を踏む。`-fno-asynchronous-unwind-tables` で回避（SP が base として有効になる）。
xyo は -fno-exceptions ビルドで unwind 情報を必要としない。CMakeLists.txt に
`WIN32 && native backend && GNU && x86_64` 限定で付加済み。

注意: この ICE は sysv 関数の無い関数でも同じ TU に sysv 関数があると発生しうる
（lower_native_cmp.cpp の ms_abi メンバ関数 constNum で発生を確認）。

## 検証状態（2026-12-20 時点）

- xyo.exe が Windows で full build・リンク成功。
- 最小スクリプト（set 変数、repeat ループ）が `--jit eager` で完走し、
  interp との出力 parity を確認。
- calculator_tests.sb3 は interp で 148/148 pass だが eager JIT では終了しない
  （コンパイルは複数スクリプト分進行するか、実行側でハング）。**このハングは
  未調査** — NATIVE-008 の xmm-resident f64 phi 実験（HEAD 803a419、Linux でも
  crashy/hangy と報告済み）由来の可能性と Windows 固有の可能性がある。
  切り分けは Linux での同 fixture 再現確認から。

## ツール

- `tools/annotate_jit_abi.py`: 注釈の機械適用
- `tools/check_jit_abi.py`: extern "C" helper 定義の注釈漏れ検査

## 残タスク

1. calculator_tests eager ハングの切り分け・修正
2. execute fixtures 116 件 parity
3. ベンチマーク（Windows native vs interp）
4. tests/platform/native_callframe_revision_smoke.cpp の setenv → `_putenv_s`
5. 既定 backend 昇格評価（CMakeLists は現在 `NOT WIN32` でのみ native 既定）

## 根本原因の特定と修正完了（2026-12-20 後半）

### Windows 固有の ABI 不一致 — 局所前方宣言の注釈漏れ

定義側（rt.cpp 等）の注釈だけでは不十分だった。**ホスト側の各 TU が持つ
xyo_* helper の局所前方宣言も未注釈だと、その TU 内の直接呼出しが ms_abi で
marshaling され ABI 不一致になる**。特に致命だったのは:

1. `xyo-mir` の `EvalHooks`（コンパイル時定数畳み込みフック）— プレーン型の
   関数ポインタに sysv 関数のアドレスが入り、畳み込みインタプリタがゴミ値を
   生成。ループ畳み込み（foldConstantRepeatLoops）がゴミ値で暴走し、
   calculator_tests の「コンパイル hang」（実はメモリ 33GB 消費する畳み込み
   無限ループ）を引いていた。
2. `frontend_analysis.cpp` 等の局所宣言経由の直接呼出し。

症状の決め手: ループ内 join の結果がタグ上位 16bit を失った生ポインタになり、
`5.36e-312` のような tiny-double の文字列表現として印字される。

### 修正

- `tools/annotate_jit_decls.py`: 局所前方宣言 299 箇所を機械注釈
  （backend_llvm.cpp / frontend_analysis.cpp / sequencer.cpp / wasm 系 / core.cpp）
- `frontend_analysis.cpp`: EvalHooks への登録は ms_abi thunk 経由に
  （xyo-mir を backend 非依存に保つため mir 側は無変更）
- 常駐 phi 実験（NATIVE-008）に XYO_NATIVE_NORESIDENT=1 ゲート追加
  （無効化しても症状は変わらず、実験は無実と確認）

### 検証結果（Windows native、--jit eager、checksum 検証つき）

| fixture | 結果 | 時間 |
|---|---|---|
| calculator_tests | 148/148 pass | - |
| fib_27 | check 一致 | 5-6ms（Linux 参考 13ms） |
| micro_loop 50M | check 一致 | fold で 0ms |
| micro_read 50M | check 一致 | 231ms |
| micro_write 50M | check 一致 | 220ms |
| micro_append 20M | check 一致 | 24ms |
| v_lists（独自） | parity 一致 | interp 比 137x |
| micro_loop（独自） | parity 一致 | interp 比 111x |

### 残課題

- numeric-ir-smoke の signbit assert（ホスト単体テスト、-0.0 保持。要調査）
- tests/platform の setenv → win_setenv_compat.hpp で対応済み（ビルド未確認）
- scratch-bench フルスイート（未チェックアウト）
- hotspot モードでの検証（mega 既定経路）
- 既定 backend 昇格評価
