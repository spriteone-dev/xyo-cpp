# AArch64 native emitter の命令数削減（2026-12-20、MACOS-002）

## 変更

`a64_emit.cpp` の生成命令数を減らす peephole 群:

- 64 bit 即値 materialize を MOVZ 起点/MOVN 起点の命令数で選択
- disp=0 の qword indexed load/store を `LDR/STR [Xn, Xm, LSL #3]` 1 命令化
- `andRR` を AND+TST から ANDS 1 命令化
- encodable な `cmpImm` を即値 `subs/cmn` へ
- `push/pop` を pre/post-indexed `str/ldr` 1 命令化

AOT relocation 用の `movImm64(dst, 0)` だけは patcher が固定長を前提に
するため従来の 4 命令プレースホルダを残し、relocation を伴わない即値のみ
短縮する。

## 静的検証

`llvm-mc-14` で追加した命令 encodings を確認済み。MOVZ/MOVN 選択は
10,000 個の乱数 64 bit 値で Python シミュレーションし、元の値へ復元
できることを確認した。

## 生成命令数

AOT object の code section は AArch64 では script ごとに 4 KiB padding
されるが、emitter が生成する実命令は全て非ゼロ 32 bit word なので、
非ゼロ word 数を生成命令数の指標に使える。

- `examples/optimize_demo.sb3`: 4,102 → 3,617 命令（-11.8%）
- scratch-bench `performance.sb3`: 278,167 → 249,189 命令（-10.4%）

## correctness

qemu-user AArch64 cross build で `optimize_demo.sb3` の JIT smoke、
`--aot` object load/run smoke、scratch-bench performance 47/47 が完了
した。base/opt の interleaved 2 rounds では非 scheduler workload の
checksum が全て一致した。`sched_threads` も停滞せず数百万 ops まで進行
した。

qemu-user の wall-clock は translation block の区切りに敏感で、
`loops_repeat` などが命令数削減と逆方向に大きく揺れた。したがって速度の
採用根拠は qemu 時間ではなく、上記の生成命令数と macOS arm64 CI での
 smoke/correctness に置く。
