# scratch-bench projects: SbexeBoost との差の調査 (2026-12-20)

## 結論

- SbexeBoost のページは既定で **速度優先プリセット**（`settingTurbo` checked・
  `settingFramerate=60`・renderScale 0.75・workBudget 0.85）が有効。
  `projects` スイートの前提（30 fps・turbo なし、`projects/README.md`）と
  食い違っていたため、非 turbo の他ランタイムと比較して極端に有利だった。
  `scratch-bench/runtimes/sbexeboost.mjs` でページの操作 UI から
  performance を off・turbo false・30 fps・renderScale 1・workBudget 0.75 に
  正規化した。再測定では SbexeBoost は Bloons 16.0s / Doom 9.97s /
  Navier 16.3s / Linux 14.7s / SGBE 2.11s / Glue3D 328/479 tick (32.6s)。
- xyo 側は Linux プロジェクトの **新規 OOM**（6 GB 制限超え）を修正した。
  原因は 3 つ:
  1. `applyTwProjectOptions` が `_twconfig_` を探すために targets 全体を
     ディープコピーしていた（67M 要素の RAM リストを含む → 数 GB の重複）。
     comments だけの最小 root を渡すよう修正。
  2. `jsonParse` の配列が vector の倍々成長で巨大な一時バッファを持っていた。
     配列要素数を先読みして `reserve` する。
  3. SList の初期値ロードで上限超過後も全要素を SStr/Value に変換していた。
     上限到達で打ち切る。
  結果: Linux のロード時ピークは ~15 GB → 4.08 GB、6/6 完走できるようになった。
- ホットな JIT ヘルパの割当・呼出しを削減した:
  - コスチューム名 SStr をロード時に 1 回作って Costume にキャッシュし、
    `Runtime::markRoots` で GC ルートにする（Linux は 1133 文字の名前を
    1 tick に ~360k 回返していた）。
  - `looks_seteffect` / `looks_changeeffect` は ASCII 名をスタック上で
    lower-case して割当なしにする。`GraphicEffects` はそのまま。
  - `touching` のメニュー文字列を UTF-16 コピーせず string_view で扱う。
    `isTouchingSprite` の clone 候補ベクタを小さい数はスタックに置く。
  - 接触マスク (`ignoreGhost`) では color/brightness/ghost が alpha を
    変えないため、効果テクスチャを作らず元のスキンを使う。
  - ネイティブ JIT の `list.replace` は範囲外が数値インデックスなら
    helper を呼ばず no-op にする（Linux の --list-limit 200000 で
    67M 範囲への書き込みが 80M helper 呼び出しになっていた）。
  - `mod(floor(div(x,K)),M)` 融合のガードを負の x と非整数まで広げた
    (floor を明示し、負の倍数の -0 を保持)。
- 見込み: `--fps 0` の非計測環境で Linux の 20 frame は 9.6s → 7.0s
  (プロファイラビルド)。ただし Linux は 1 tick あたり ~4M 回の RAM 書き換えが
  ある重い計算で、ネイティブ JIT の生成コードは依然として TurboWarp より
  かなり遅い。残課題はボックス値のループ内タグ検査・数値変換のコード品質。
- 注意: 計測中は他のエージェントのビルドで load average ~9 だったため、
  絶対値はぶれる。project の比較は正規化後の SbexeBoost と同条件で再計測すること。

## 検証

- `build-native/xyo test refs/scratch-vm/test/fixtures/execute --jit eager|off`:
  native は両モード 115/116（既知の `control-stop-all-leaks.sb2` のみ）。
- `build-llvm/xyo test ... --jit eager|off`: 115/116（同じ既知失敗）。
- `build-native/tests/xyo-tests`: 全チェックパス（80466 checks 等）。
- `build-native/tests/xyo-render-tests`: 既存の pen raster check (128) が
  環境依存で失敗。ghost-modulation などの効果・接触系はパス。
