# WASM バックエンドのインクリメンタルコンパイル（2026-12-21）

## 目的

スクリプトの編集・再コンパイル・clone のような「同じ内容のモジュールが
繰り返しコンパイルされる」状況で、変わっていない部分のコンパイル・
instantiate・Binaryen 最適化を再実行しない。ブロック差し替え API
（`wasm-block-swap-api-2026-12-21.md`）と組み合わせると、編集時には
変更ブロックだけがコンパイルされ、残りはキャッシュヒットで即座に
再利用される。

## 設計: 内容アドレス化モジュールキャッシュ

`src/wasm/module_cache.{hpp,cpp}`。

### 正当性（なぜインスタンスを共有してよいか）

生成 wasm モジュールは **mutable global を持たない**（`wasm_emit.hpp`
の `addGlobal` はどの生成経路からも使われていない）。すべての状態は
import された共有線形メモリのスロット経由（ホスト側が管理）で、
インスタンス内部に保持される状態は存在しない。したがって **同一
バイト列のインスタンスは共有して観測的に等価**。

### キーと一致判定

- キー: FNV-1a 64bit ハッシュ + バイト長 + `entryKind`（Hot/Numeric で
  登録テーブルが違うため）
- 正しさはハッシュではなく **バイト列の完全一致検査** が担う
  （ハッシュ衝突は誤共有にならない）
- コンパイラ出力は決定的（selftest で同 Program の 2 回コンパイルが
  バイト一致であることを検証済み）

### 所有権（参照カウント）

- acquire（instantiate 要求）毎に refs+1、`wasm::release` で refs−1
- refs が 0 になったときだけ JS 側へ実際の release を送る
- 異なる HotCode 同士が同一ハンドルを保持しても、片方の破棄で他方の
  モジュールが消えることはない（二重 release 保護にもなる）
- メモリは「個別内容の数」に比例するだけで、再コンパイル回数には
  比例しない

### 統合

- `host_bridge.cpp` の `wasm::instantiate()` が `instantiateModuleCached`
  を通る。`wasm::release()` は `releaseModuleCached` を先に試し、管理外
  ハンドル（-1 や生 instantiate 由来）のみ生パスへ落とす
- compile パス（backend_wasm/nested_jit/block_swap/full_aot）は既存の
  `wasm::instantiate` をそのまま呼ぶだけで自動的にキャッシュの恩恵を
  受ける（透過的）
- AOT capture はキャッシュヒット時も渡された bytes（内容一致）を
  記録するので正確
- `XYO_WASM_INCREMENTAL=0` で無効化（生 instantiate に直通）

## 発見したツールチェーン問題

**Emscripten -O2 下で `std::unordered_multimap::equal_range` が既知
キーに対し空レンジを返す誤コード生成が観測された**（ハッシュ・len・
kind が完全に一致するキーが `count()==0` になる）。ワークアラウンド
としてルックアップはバケット走査（`bucket(key)` + `begin/end(bucket)`）
で行う。ネイティブでは問題なく、wasm でもバケット走査は正しく動く。
libstdc++/libc++ のヘッダ最適化境界の問題と思われる。

## 検証（2026-12-21、ビルドは `-j 16`）

| 検証 | 結果 |
|---|---|
| ネイティブ `wasm_module_cache` ユニット | PASS（ヒット・参照カウント・退去・失敗未登録・二重 release・ハンドル再利用） |
| ネイティブ `xyo-tests` 全体 | PASS |
| Emscripten `wasm-selftest` 第 4 段 | PASS（決定性・dedup・hits 計数・共有生存） |
| Emscripten `wasm-selftest` 既存 3 段 | PASS（swaptest 含む） |
| execute fixtures（WASM JIT） | 114/114 PASS |
| clone fixture（`order-clones-static-2.sb2`） | **hits=3 misses=1** — 4 スクリプトが同一 114 バイトリージョンで、2 回目以降の compile は instantiate/Binaryen を完全スキップ |
| `XYO_WASM_INCREMENTAL=0` | dedup が発生しないことを確認（キャッシュ起因であることの対照） |

## 限界と今後

- **コンパイル自体（Program→bytes）は毎回走る**。builtin emitter は
  高速なので律速ではないが、Binaryen C API 経路や構造的キーでの
  compile 出力キャッシュは今後の余地。
- refs が 0 になるとインスタンスは退去され、再度必要になれば再
  instantiate する（Binaryen 最適化も再実行）。「cold でも残す」
  LRU キャッシュはトレードオフ（メモリ vs 再 instantiate コスト）
  なので現状は最も単純な即時退去。
- numeric CFG（`invokeNumeric`）のモジュールも entryKind=2 で同一
  仕組みに乗る。
