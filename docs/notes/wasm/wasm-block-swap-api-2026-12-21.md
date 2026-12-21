# WASM バックエンド ブロック差し替え API（2026-12-21）

WASM HotSpot バックエンドのコンパイル済みコードを実行時に差し替える API。
2 つのレイヤからなる。

## 1. モジュール単位の差し替え（`src/wasm/block_swap.{hpp,cpp}`）

`wasm::swapHotModule(HotCode&, SwapKind, index, replacementProgram, options)`
が、HotCode を構成する個々の wasm モジュールハンドルを置き換える。

対象（`SwapKind`）:

| kind           | 対象ハンドル                     | 備考                          |
| -------------- | -------------------------------- | ----------------------------- |
| `Prefix`       | `HotCode::handle`                | 先頭/全体モジュール           |
| `LoopBody`     | `loops[i].bodyHandle`            | ループ本体                    |
| `LoopCondition`| `loops[i].conditionHandle`       | until/while/forEach のみ      |
| `LoopSuffix`   | `loops[i].suffixHandle`          | ループ後続+次ループ count     |
| `Region`       | `hybridRegions[i].code->handle`  | hybrid スクリプトの region    |

性質:

- **トランザクション的**: compile → instantiate が完全に成功してから
  ハンドルを書き換える。失敗時は HotCode を一切変更しない。
- **ABI 契約**: 置換 Program は対象と同じスロットレイアウト
  （`slotIds` 一致、または空なら `nSlots` が base か base+1(キャプチャ)）
  でなければ `SwapError::AbiMismatch` で拒否される。変数バインドは
  実行時に `code.slotIds` で行われるため、レイアウトが同じなら意味が
  変わっても安全に差し替わる。
- **タイミング**: スケジューラパスの境界（invokeSegment の実行中でない
  とき）に呼ぶこと。Emscripten は同期実行なのでパス間なら常に安全。
  実行中のループ継続（`wasmLoopIndex`/`wasmLoopRemaining`）は新しい
  モジュールでもそのまま継続する — 挙動を変えるのが目的なので、
  意味的整合は呼び出し側の責任。
- `swapHotModuleBytes` は既にコンパイル済みの wasm バイト列を直接
  差し替える低レベル版。

## 2. スクリプト単位の差し替え（`JitEngine::swapCompiledScript`）

`jit->swapCompiledScript(top)` は、トップブロック `top` のスクリプトに
ついて:

1. キャッシュ済みの CompiledScript を退役リスト `retiredSwapped_` へ移す
   （メモリは解放しない — 実行中スレッドが `thread.compiled` 経由で
   参照し続ける可能性があるため。WASM では HotCode の shared_ptr ごと
   保持され、JS モジュールの release も遅延される）。
2. `failed_` マーク・HotSpot プロファイル・依存解析キャッシュを
   そのスクリプトだけ削除する。
3. 非同期コンパイルの待機/完了キューから当該スクリプトを除去する。

以降の spawn では再コンパイルが走り、新しいブロック内容に基づく
コードで実行される。既に走っているスレッドは旧コードのまま最後まで
走る（spawn 時にポインタが束縛されるため）。`invalidate()` と違い
他スクリプトのキャッシュは保持される。

## 検証

- ネイティブ: `tests/unit/test_wasm_block_swap.cpp`（対象解決・境界外・
  ABI 不一致拒否・失敗時の無変更・診断出力）。`xyo-tests` に集約。
- Emscripten: `wasm-selftest` 第 3 段（`jit_selftest.cpp`）で
  `v0=5` のモジュールを `v0=42` へ差し替え、実行結果が 42 になること、
  ABI 不一致が拒否されることを実機確認。

## ビルド時コア数

並列度は `-j` で指定する（AGENTS.md 方針）。この変更の検証では
`cmake --build build -j 16`（20 コア環境）を使用。cgroup 等の
特権的な制限は使わない。
