# Native backend → HTML エクスポート

`xyo html <project.sb3> -o <outdir> [--runtime <dir>]` は、native バックエンドの
xyo-dialect → WebAssembly 直接 lowering (`lowerNativeWasm`) でスクリプトを
事前コンパイルし、`index.html` + 付属ファイル群のブラウザアプリを書き出す。

## 手順

以下は `packages/xyo-cpp/` をカレントディレクトリにする。ビルド済みの
`xyo` は `build-native/xyo` 等（以下 `xyo` と表記）。

ブラウザ用ランタイムは xyo 実行ファイルへ同梱済み。そのまま書き出せる:

```sh
xyo html project.sb3 -o my-app
```

書き出し中は標準エラー出力に全 5 工程の進捗を表示する。WASM 変換の割合は
処理済みイベントスクリプト数 / 全イベントスクリプト数で、インタプリタに回す
スクリプトも処理済みに含む。`--no-progress` で進捗だけを非表示にできる。

`--runtime <dir>` または `XYO_WEB_RUNTIME=<dir>` を指定すると、同梱ランタイム
の代わりにそのディレクトリの `browser.js`, `browser.wasm`, `player.js`,
`index.html` を使う。

出力先は未作成のディレクトリ。`index.html` を静的サーバで配信する
（`file://` は対象外）:

```sh
python3 -m http.server 8000 --bind 127.0.0.1 --directory my-app
```

起動前に 30 FPS（Scratch 標準）または 60 FPS を選べる。これは描画だけでなく
スクリプトの実行周期の設定なので、フレーム数で移動量などを決める作品は
60 FPS で動きが速くなる。音声の再生速度は FPS に連動しない。
再生中は画面上部に目標 FPS と実測 FPS を表示する。実測値はブラウザの
リフレッシュレートではなく、ゲームが描画を完了した回数を経過秒数で割った値。
タブを切り替えたときは計測をリセットする。

HTML 版の効果音と BGM は Web Audio で非同期にデコードし、同じ音源の再生時には
デコード結果を再利用する。描画やスクリプトの処理中も再生中の音が続く。
Web Audio を初期化できない環境では従来の SDL 経路を使う。

### フレーム待機と入力レイテンシ

ブラウザ版のフレームペーシングは `std::this_thread::sleep_for` ではなく
**`SDL_Delay` を使う**。Emscripten の単一スレッド構成では
`sleep_for`→`nanosleep` がメインスレッドのビジーループにコンパイルされ、
スラック時間中にブラウザへ一切制御が戻らない（ブラウザへ制御が戻るのは
SDL の present 内部の `emscripten_sleep(0)` だけで、1 フレームに一度きり）。
このためスラック中の入力イベントはディスパッチ自体が次々フレームまで
遅れ、キー押下→スクリプト処理の遅延が平均 50ms 超・最大 2 フレーム以上に
なっていた。`SDL_Delay` は Asyncify 経由の `emscripten_sleep` なので
スラック全体でブラウザへ制御が戻り、入力は最悪でも次フレームで処理される。
実測（headless Chrome、キー押下→リスト出力、30 FPS）: 平均 52ms → 24ms、
最大 79ms → 38ms。step が予算を超過したフレームでも `SDL_Delay(1)` で
最低 1 回はブラウザへ戻るため、重いプロジェクトでの入力飢餓も起きない。
残る構造的な床は Scratch 同様「入力はフレーム先頭でまとめて処理」の
1 フレームで、60 FPS 選択で半減できる。根本的にさらに下げるには VM の
Worker + OffscreenCanvas 化が必要。

同梱ランタイムを更新する場合だけ、`prepare.py` で再生成する（emsdk 必須、
LLVM 不要）。`runtime/native-html/` にコンパクトな埋め込み用資産を書き出す:

```sh
source "$HOME/.emsdk/emsdk_env.sh"
python3 tools/native-html/prepare.py \
  --output .xyo-native-html/runtime \
  --embed-output runtime/native-html \
  --build-root .xyo-native-html -j 4
```

`tools/native-html/prepare.py` は `-DXYO_JIT_BACKEND=native` の Emscripten
ブラウザビルドを作り、`browser.js`, `browser.wasm`, `player.js`, `index.html`,
`runtime.json` を出力する。`--embed-output` では `browser.wasm` を zlib 圧縮した
`browser.wasm.z` と 3 テキスト資産を `runtime/native-html/` へ書き、CMake が
`cmake/embed_binary.cmake` で xyo へ埋め込む。`player.js` には Web AOT と同じ
SHA-256 検証と SVG ラスタライズ処理を同梱する。
`-DXYO_EMBED_NATIVE_HTML_RUNTIME=OFF` でビルドした場合は同梱ランタイムが
無くなり、`--runtime` / `XYO_WEB_RUNTIME` の指定が必要になる。

## 出力内容

```text
my-app/
  index.html
  player.js
  browser.js
  browser.wasm
  project.sb3
  aot.json      # native-wasm バンドル（事前生成モジュール）
  svg.json      # 参照 SVG コスチュームのソースとスケール
  build.json    # 件数と SHA-256
```

`aot.json` は 2 種類のモジュールを格納する。直接変換した `native-wasm-v1` は
（トランザクション型 `f(slots) -> status` ABI）と、スロット/リスト
バインディングのメタデータを持つ。文字列リテラルはプロセス依存の
`SStr*` を埋め込まず、固定幅 i64 定数 + `literals`/`relocs` メタデータとして
保存し、ブラウザ側のローダーが実行ランタイムの文字列ポインタへ
再配置する。

直接変換できない場合は `full-aot-v1` の生成を試す。待機、非 warp ループ、
描画などの処理を、再開位置を保持する WASM とランタイム関数に変換する。
`directScripts + resumableScripts == compiledScripts` で、いずれも書き出し時に生成する。
どちらにも変換できない場合は `build.json` の `fallbackScripts` に数え、
HTML 版ではインタプリタで実行する。件数は変換結果で、実行時のガード失敗などは含まない。
イベントの初回発火時にブラウザのメインスレッドでプロジェクト全体を再解析しないため、
場面の切り替えやクローン生成時に再コンパイルで描画と入力が止まるのを防げる。
同じ理由で、インタプリタから初めて呼ばれた warp 手続きの単独 JIT も HTML 版では
無効にする。事前生成モジュールに含まれる手続きは引き続き WASM で実行する。
`compiledScripts + fallbackScripts == totalScripts` が常に成り立つ。

## 検証

```sh
cd packages/xyo-cpp
# C++ unit smoke (bundle / reloc metadata / output directory)
build-native/tests/xyo-native-html-smoke

# 同梱ランタイムで生成したアプリを Chrome で再生
build-native/xyo html tests/fixtures/native_wasm_warp.sb3 -o .xyo-native-html/demo
node tools/native-html/test-browser.cjs .xyo-native-html/demo
```

`tests/fixtures/native_wasm_warp.sb3` は warp 手続き内の `repeat 100` で
変数を増やし、結果をリストへ追加する。ブラウザテストは事前生成モジュールが
読み込まれたこと（`xyo-native-wasm: loaded`）と、リスト出力が `100` に
なることを確認する。

## 単一ファイル書き出し（`--single`）

`xyo html project.sb3 -o out --single` は全アセット（browser.wasm /
project.sb3 / aot.json / svg.json / build.json）を gzip+base64 で
`index.html` に埋め込み、`browser.js` と player もインライン化する。
生成された `index.html` はサーバー不要で、`file://` で直接開ける単一ファイル。
ブラウザ側の展開は `DecompressionStream('gzip')` を使う。
単一ファイルではファイル間 SHA-256 照合は行わない（ペイロードと player が
同一ファイル = 同一信頼単位のため意味を持たない）。

## ブラウザ上でのエクスポート（xyo.html playground）

Emscripten ブラウザビルド（`cmake/emscripten.cmake` + `-DXYO_WASM_BROWSER=ON`
+ `-DXYO_JIT_BACKEND=native`）で生成される `xyo.html` には
**「HTML 書き出し」**ボタンがある。sb3 をドロップして読み込んだ状態で押すと、

1. WASM 内の `_xyo_compile_html`（`src/wasm/native_wasm_export.cpp`）が
   `xyo html` と同じコンパイルパイプラインをブラウザ内で実行し、
   aot.json / svg.json を MEMFS に出力
2. shell の JS（`web/shell.html`）が自分自身の `xyo.js` / `xyo.wasm` を
   fetch し、`CompressionStream('gzip')` + base64 で単一ファイル HTML を組み立て
3. `<name>.html` としてダウンロード

つまり CLI なしで「sb3 をドロップ → 単一 HTML をダウンロード」までが
ブラウザだけで完結する。player/index テンプレートは
`tools/native-html/inject_templates.py` が `runtime/native-html/` から
`shell.html` へ JSON 文字列として埋め込む（`runtime/native-html/player.js` /
`index.html` を編集したら再実行）。埋め込みは `<` を JSON の `\u003c`
エスケープに置き換え、`</script>` がシェルの script 要素を壊さないように
している（html-minifier-terser もこの生テキストを解析するため必須）。

注意: コンパイルは同期実行なので大きなプロジェクトでは数十秒ページが
応答しなくなる。`crypto.subtle`（SHA-256）は `http(s)` / `file://` の
いずれでも利用可能。

