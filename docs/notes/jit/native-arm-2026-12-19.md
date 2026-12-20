# ARM 系ネイティブバックエンド（LLVM 非依存）と ARMv7 interpreter 対応

日付: 2026-12-19  
対象: `packages/xyo-cpp/src/jit/native/`, `src/engine/fiber*`, `src/core/gc.cpp`, CMake

## AArch64 ネイティブ JIT/AOT

- `a64_emit.hpp/.cpp` を追加し、既存 `lower_native` が使う `Emitter` API を
  AArch64 機械語で実装した。x86 のレジスタ役割を AAPCS64 の
  x0..x7 / v0..v7 / callee-saved x19..x29 へマップし、内部 x86 風 ABI は
  転送用 shim で吸収する。
- 生成関数は x86 の 8 バイトスタック互換フレームを持ち、C からの entry /
  parfor callback / coroutine resume は host adapter 経由で呼ぶ。
  prologue の `mov rbp,rsp` で LR を `[rbp+8]` に保存し、`ret` で復元する。
  AArch64 では `x29` が標準フレームレコードになるため Windows ARM64 の
  スタックウォーク要件も満たす。
- HLT の条件分岐は x86 の CF/SF/ZF/OF 相当を AArch64 条件コードへ変換する。
  add/sub/論理/shift は lowering が依存するフラグだけ再現する。
- AOT relocation は `movz/movk` 4 ワードを loader で書き換える。各 script は
  4 KiB 境界に配置し、ADRP+ADD のページ計算を base 非依存にしている。
- ExecMem は AArch64 で 4 KiB アライン、I-cache invalidate、
  Apple Silicon では `MAP_JIT` + `pthread_jit_write_protect_np`、
  Windows ARM64 では `FlushInstructionCache` を使う。
- 既定バックエンド: Linux/macOS/Windows ARM64 の AArch64 は `native`。
- 検証: `aarch64-linux-gnu-g++` + `qemu-aarch64-static` で
  execute fixtures 115/116（既知の control-stop-all-leaks のみ失敗）、
  xyo-tests 全 0 failures、`test_lower_native` 39 checks、
  既定 Mega プリセットでも execute 115/116、
  AOT の basic / comparison-matrix / quicksort / parfor 実行一致。
  Windows ARM64 は LLVM-MinGW で `xyo.exe` のクロスビルド・リンクまで成功
  （実行は未検証）。macOS は fiber_aarch64.S の Apple ターゲット向け
  クロスアセンブルと exec_mem.cpp の `__APPLE__` 分岐の構文検査まで
  確認（実行は未検証）。

## ARMv7 (AArch32) interpreter

- `fiber_armv7.S` を追加し、VFP d8-d15 と r4-r11/sp/lr を保存する
  context switch を実装。`FiberRegs` と GC の scheduler SP も対応。
- 32-bit ARM には `__int128` がないため `core/int128_compat.hpp` を追加。
  `__int128` があるコンパイラではエイリアス、ない場合は 2 ワードの
  `xyo_i128` で +,-,*,shift,比較を実装する。
- 64-bit atomic のため `libatomic` をリンク。
- CMake の既定: 32-bit ARM では `XYO_JIT=OFF`（LLVM 不要な interpreter）。
  `XYO_JIT_BACKEND=native` を明示すると未対応エラーにする。
- 検証: musl armv7 クロスツールチェーン + `qemu-arm-static` で
  execute fixtures 115/116（同じ既知の 1 件のみ失敗。既定 Mega 環境でも
  同じ結果）。
  interpreter-only 構成の `xyo-tests` もビルド・実行でき、全スイート
  0 failures（x86 emitter / LLVM 専用 / JIT 専用テストは構成により除外）。
- musl の `pthread_getattr_np` はスタック範囲探索に `mremap` ループを
  使い、qemu-user 上でハングするため、非 glibc Linux の GC は
  `/proc/self/maps` から現在のスタック写像を求めるフォールバックを使う。
- **未実装**: ARMv7 のネイティブ JIT/AOT emitter。ARMv7 で高速 JIT が必要な
  場合は LLVM バックエンド（`-DXYO_JIT=ON -DXYO_JIT_BACKEND=llvm`）を使うか、
  将来 AArch32 emitter を追加する必要がある。
