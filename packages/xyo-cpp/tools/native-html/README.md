# native-html

`xyo html` 用のブラウザランタイム（`XYO_JIT_BACKEND=native` の
Emscripten ビルド）とプレーヤーテンプレート。完成したランタイムは
`runtime/native-html/` に同梱され、xyo 実行ファイルへ埋め込まれる。
通常は `prepare.py` を実行しなくても `xyo html project.sb3 -o out` が使える。

同梱ランタイムを更新するとき:

```sh
source "$HOME/.emsdk/emsdk_env.sh"
python3 tools/native-html/prepare.py \
  --output .xyo-native-html/runtime \
  --embed-output runtime/native-html -j 4
```

`--embed-output` は `browser.js`, `player.js`, `index.html` と
zlib 圧縮した `browser.wasm.z` を書き出す。CMake の
`XYO_EMBED_NATIVE_HTML_RUNTIME`（既定 ON）がこれらを xyo に埋め込む。

詳細は `docs/wasm/native-html.md`。
