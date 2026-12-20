# mc2sb3 — Minecraft ワールドを Scratch 3 で歩き回るビューアに変換

Minecraft Java Edition のワールドデータ（Anvil の `.mca`）を読み込み、Scratch 3 / TurboWarp で開ける `.sb3` を生成するツールです。生成したプロジェクトは、Scratch のペンと「画面を再描画せずに実行」するカスタムブロックだけで動く 3D ビューアになります。

![synthetic world](examples/synthetic_world.png)

参考元は `City 3D 400.0k poly model demo.sb3` です。あのプロジェクトが示していた「リストにジオメトリを持ち、毎フレーム画面座標へ投影してソフトウェアラスタライズし、ペンで描く」という考え方を、Minecraft のボクセルデータ向けに独立実装しました。参考元のブロックやアセットはコピーしていません。

## 何ができるか

- Minecraft の `.mca` / `level.dat` を読み、Scratch 3.0 / TurboWarp 用の自己完結した `.sb3` に変換します。
- 既定の内部解像度は **480×360（`--scale 1`）** です。
- **テクスチャ付きブロックモデルモード**（`--client-jar` または `--models`）では、Minecraft のリソースパック/クライアント JAR にある次のデータを使います。
  - blockstates（variant / multipart とブロック状態プロパティ）
  - block models（親モデル、elements、面の UV、面の回転、要素の回転/scale、tintindex）
  - textures（PNG、平均色ではなくドット単位の色）
  - 立方体の面は greedy meshing で結合し、階段・スラブ・ドア・フェンス・植物などは個別の面ジオメトリとして描きます。
- アセットを指定しない場合は、従来どおりブロックごとの近似色による軽量なフラット描画になります（階段などはフルブロック扱い）。
- WASD 移動、矢印キー視点、Q/E 上下、Space 加速。HUD は独立したスプライトなので、ペンで部屋の中を描いても操作説明が読めます。

## 必要なもの

- Python 3.10 以上（追加の Python ライブラリは不要。標準ライブラリだけで動きます）
- 変換したい Minecraft Java Edition のワールド
- テクスチャ付きモデルモードを使う場合は、次のどちらか
  - Minecraft クライアント JAR（例: `libraries/net/minecraft/client/26.2/26.2.jar`）
  - `blockstates` / `models` / `textures` を含む Java リソースパック（zip またはフォルダ）
- 生成した `.sb3` を動かす Scratch 3.0 または TurboWarp（テクスチャ付きの重いプロジェクトでは TurboWarp 推奨）

Minecraft 本体のインストールは必須ではありません。フラット描画だけならアセットは一切不要です。

## 使い方

```sh
cd tools/mc2sb3

# 1) フラットカラー（高速・アセット不要）
python3 mc2sb3.py /path/to/saves/MyWorld -o MyWorld.sb3

# 2) テクスチャ付きブロックモデル（クライアント JAR から）
python3 mc2sb3.py /path/to/saves/MyWorld -o MyWorld.sb3 \
  --client-jar "/path/to/libraries/net/minecraft/client/26.2/26.2.jar"

# 3) リソースパックだけでテクスチャ付きにする
python3 mc2sb3.py /path/to/saves/MyWorld -o MyWorld.sb3 \
  --models --resource-pack ./MyPack.zip

# 4) クライアント JAR + リソースパック（同じパスのファイルはパックを優先）
python3 mc2sb3.py /path/to/saves/MyWorld -o MyWorld.sb3 \
  --client-jar "/path/to/.../26.2.jar" --resource-pack ./MyPack.zip

# このリポジトリの VanillaCargoSample を貨物室まわりで切り出す例
python3 mc2sb3.py "/path/to/saves/VanillaCargoSample" \
  -o VanillaCargoSample.sb3 \
  --center-chunk 0,-1 --radius 2 \
  --y-min -36 --y-max -12 \
  --client-jar "/path/to/.../26.2.jar" \
  --camera "8.5,-21.5,-2.5,180,-20"
```

`--client-jar` を指定すると自動的にテクスチャ付きモデルモードになります。毎回指定するのが面倒な場合は、環境変数 `MC2SB3_CLIENT_JAR` または `MINECRAFT_JAR` にパスを入れておくこともできます。

```sh
MC2SB3_CLIENT_JAR="/path/to/.../26.2.jar" \
  python3 mc2sb3.py /path/to/saves/MyWorld -o MyWorld.sb3
```

生成した `.sb3` を Scratch 3.0 または TurboWarp で開き、緑の旗を押すと始まります。Scratch の各リストは 200,000 要素までという制限があります。テクスチャ量や面数が上限に近づいたら、`--radius`、`--y-min/--y-max`、`--scale`、`--tex-size 8` で調整してください。

### 操作

| キー | 動作 |
| --- | --- |
| W / S | 前進 / 後退 |
| A / D | 左へ平行移動 / 右へ平行移動 |
| ← / → | 視線を左 / 右へ回す |
| ↑ / ↓ | 視線を上 / 下へ向ける |
| Q / E | 下降 / 上昇 |
| Space | 加速（押している間） |

初期カメラは、レベルデータにスポーン地点と向きがあればそこから始めます（目線の高さは足元から 1.62 ブロック）。すぐ前が壁で視界が悪い場合は、自動でいちばん開けた水平方向へ振り向きます。`--overview` を付けると、選択範囲全体を見下ろす俯瞰カメラになります。`--camera` を指定すると自動選択より優先されます。

`--camera x,y,z,yaw,pitch` の座標はワールドのブロック座標です。`yaw=0` で +Z 方向、`yaw` が増えると +X 方向へ回ります。`pitch` は上が正です（負の値で下を見ます）。Minecraft の yaw/pitch とは符号の向きが違うので、レベルデータから読むときは変換しています。

## 主なオプション

| オプション | 説明 |
| --- | --- |
| `world` | ワールドフォルダ、`region` フォルダ、または `.mca` ファイル |
| `-o, --output` | 出力する `.sb3` |
| `--center-chunk X,Z` | 中心チャンク座標。既定はワールドのスポーン地点 |
| `--radius N` | 中心から読み込むチャンク半径。既定 2（5×5 チャンク） |
| `--dimension overworld\|nether\|end` | ワールドフォルダからディメンションを選ぶとき |
| `--y-min`, `--y-max` | 含める高さの範囲。地下の部屋や地表だけを切り出すのに便利 |
| `--scale 1..4` | 内部解像度の分母。1=480×360（既定）、2=240×180、3=160×120、4=120×90 |
| `--fov` | 視野角（度）。既定 70 |
| `--camera x,y,z,yaw,pitch` | 初期カメラを明示指定 |
| `--overview` | 俯瞰カメラを既定にする |
| `--resource-pack PATH` | Java リソースパック（zip またはフォルダ）。平均色と、モデル/テクスチャの上書きに使う |
| `--client-jar PATH` | Minecraft クライアント JAR。blockstates / models / textures を読み込む（指定するとモデルモード） |
| `--models` | リソースパックのブロックモデルとテクスチャを使って描画する |
| `--tex-size 8\|16` | Scratch に埋め込むテクスチャ 1 辺の画素数。既定 16。8 は軽量・低容量 |
| `--no-shade` | 面ごとの陰影を無効にする |
| `--no-partial` | `Status` が `full` のチャンクだけを使う |
| `-q, --quiet` | 進捗を表示しない |

`--scale` を大きくすると 1 ピクセルあたりのペン描画が粗くなりますが、計算量は大きく減ります。重いワールドでは `--radius 1`、`--scale 2`〜`4`、`--y-min/--y-max` を組み合わせてください。

## テクスチャ・モデルの読み込み

テクスチャ付きモードでは、指定されたクライアント JAR とリソースパックから `assets/<namespace>/...` を読みます。同じファイルが両方にある場合は `--resource-pack` を優先します。

- `blockstates/<name>.json`: `variants` と `multipart` を、セクションのパレットに保存されているブロック状態プロパティ（`facing`、`half`、`shape`、`powered` など）と照合します。
- `models/...json`: `parent` をたどり、`elements`（直方体）、`textures`（`#all` などのテクスチャ変数）、面ごとの `uv`、`rotation`、`tintindex`、`cullface` を解決します。要素の回転と `rescale`、blockstate の x/y 回転にも対応しています。
- `textures/...png`: 16×16 に正規化して Scratch のリストへ入れます。アニメーションテクスチャは先頭フレームだけを使います。`--tex-size 8` では 8×8 に落とします。
- 草・葉・水の `tintindex` には、バイオーム依存の色ではなく既定の色（草 `#79C05A`、葉 `#59AE30`、水 `#3F76E4`）を掛けます。それ以外の `tintindex` はなし（白）として扱います。
- テクスチャのアルファが 128 未満のピクセルは描画しません（切り抜き）。それ以上は不透明として描きます。半透明のブレンドは行いません。
- 面の陰影は既定の固定値（上 1.0、東西 0.82、南北 0.66、下 0.55）をテクスチャの色に掛けて、マテリアル作成時に焼き込みます。Minecraft の光量・バイオーム色・アンビエントオクルージョンは計算しません。

リソースパックの `overlay` 範囲指定や、複数パックのスタック、カスタムアイテムモデルは対象外です。クライアント JAR にないモデル・テクスチャは、リソースパックの内容か、組み込みの近似色にフォールバックします。

`--models` をリソースパックだけで使う場合は、ブロックモデルが参照する親モデルとテクスチャもそのパックに含まれている必要があります。バニラの親モデルをクライアント JAR から補う場合は、`--client-jar` も一緒に指定してください。

### 立方体と非立方体

- すべての要素が回転のないフル立方体で、blockstate の回転が Y 軸まわりの 90° 単位、面の cullface が面の向きと一致する場合は「フル立方体」として扱います。フル立方体の面は、隣接セルが **透明画素を含まないフル立方体** のときだけ隣接面を消し、残った面を同じマテリアル同士で greedy に結合します。ガラスや葉越しに不透明ブロックの面が消えて穴が見えるのを防ぐためです。透明なフル立方体どうしの間の面は残ります。草ブロックの上と側面の重ねテクスチャも 1 つのマテリアルに合成します。
- それ以外（階段、スラブ、フェンス、ドア、壁、植物、レール、バーの一部など）は、モデルの要素ごとに面を出します。面に `cullface` があり、隣が透明画素を含まないフル立方体のときはその面を消します。半ブロック同士やフェンス同士のような非フル立方体どうしの隠面は、z バッファで処理します。
- 透明なフル立方体（ガラス、葉など）は隣の不透明ブロックを隠さないため、透明ブロック同士の間の面も残り、面数は通常より増えます。そのぶん透過テクスチャの穴から奥の不透明ブロックが正しく見えます。
- `chest` / `trapped_chest` / `ender_chest` やシュルカーボックスのように、静的 block model を持たずエンティティ/ブロックエンティティとして描画されるブロックは、パーティクルテクスチャ（例: チェストは板材）を貼った簡易キューブになります。
- ベッド、看板、旗、頭、ベル、コンジット、装飾された壺、火、ネザーポータル、エンドポータルなどは、静的な立方体モデルを持たないため非表示です。チェストの中身やモブも描画しません。

## 対応しているワールド形式

- Java Edition の Anvil リージョン（`.mca`、圧縮は gzip / zlib / 無圧縮）
- 1.18 以降の `block_states` 形式
- 1.13〜1.17 の `Palette` / `BlockStates` 形式（1.16 の 64bit をまたぐパレットに対応）
- 1.12 以前の数値ブロック ID（`Blocks` / `Data` / `Add`、主な ID のみ）
- 従来の `<world>/region`、`DIM-1/region`、`DIM1/region`
- 1.21.9 以降の `dimensions/minecraft/overworld/region` 形式
- 1.21.9 以降の `level.dat` の `spawn: {pos, yaw, pitch, dimension}`

## 仕組み

1. `.mca` のチャンクを zlib で展開し、NBT のセクションからブロック名とブロック状態プロパティを取り出します。
2. 表示対象のチャンクを密度の高いボクセル配列にまとめます。
3. フラットモードでは空気に接する面を 6 方向へ出し、同じ向き・同じ色の面を greedy に結合します。テクスチャモードでは blockstate とモデルを解決し、フル立方体はマテリアル単位で greedy に結合、それ以外は要素の面を個別に生成します。
4. 面は Scratch のリストへ格納します。フラットモードは「4 頂点 + 色 + 法線 + 平面」、テクスチャモードは「4 頂点 + 4 組の UV + マテリアル ID + 法線 + 平面」です。テクスチャは `tex_pixels` リストへマテリアルごとに 16×16（または 8×8）画素を並べます。
5. Scratch 側では、緑の旗のあと `render_frame` が毎フレーム次を行います。
   - 面の法線とカメラ位置から背面カリング（テクスチャモードでは面の法線が軸に沿う場合のみ）
   - 4 頂点をビュー空間へ変換し、近クリップ面でクリッピング。テクスチャモードでは UV もクリップ点で補間
   - 透視投影して 2 つの三角形に分割
   - 三角形をスキャンラインで走査し、1/z 深度をバッファへ書き込み。テクスチャモードでは u/z・v/z を透視補正で補間し、マテリアルから 1 画素ずつ色を取り出す
   - 深度バッファの結果を横方向の色のかたまりへまとめ、ペンで線を引く
6. メインのスクリプトとは別に、キーボード入力を読んでカメラを動かすスクリプトが動きます。

## 制限と注意

- Java Edition 専用です。Bedrock Edition のワールドには対応していません。
- テクスチャモードを使うには、Minecraft のクライアント JAR か、blockstates/models/textures を含むリソースパックが必要です。フラットモードはアセット不要です。
- フラットモードでは、階段・ハーフブロックなどをフルブロックとして扱い、ドア・フェンス・植物などの薄いブロックは表示しません。
- テクスチャモードでも、エンティティ/ブロックエンティティとして描画されるもの（チェスト、ベッド、看板、旗、頭、ベル、コンジット、装飾された壺、ポータル、火、チェストの中身など）は、簡易キューブまたは非表示になります。モブや落下中のアイテムなどは描画しません。
- 透明・半透明のブレンドは行いません。アルファ 128 未満の画素は切り抜き、128 以上は不透明として描きます。ガラスや水、氷は本来の半透明の見た目とは異なる場合があります。
- Minecraft の光量、影、アンビエントオクルージョン、バイオーム固有の色は計算しません。面の陰影は固定の上下左右係数です。
- 未知のブロックやモデルが見つからないブロックは、組み込みの近似色、またはパーティクルテクスチャの簡易キューブになります。HUD に色未定義ブロックの数が出ることがあります。
- 選択範囲の外側は空気として扱うため、範囲の端では地形や部屋が切り取られて断面が見えます。`--y-min/--y-max` で切った場合も同様です。
- カメラはブロックとの当たり判定を持ちません。ブロックの中へ入ることもできます。植物などの非フル立方体のすぐ内側に入ると、そのモデルの面が大きく見えることがあります。
- 1 つの Scratch リストに 200,000 要素までという制限があります。面数が 200,000 を超える場合や、`tex_pixels` が 200,000 要素を超える場合は変換を中止します。`--tex-size 8`、`--radius`、`--y-min/--y-max`、`--scale` で調整してください。
- 1 フレームの処理は `warp="true"` のカスタムブロックで行っていますが、処理が長い場合は Scratch の仕様により途中で制御が戻ることがあります。重いワールドでは TurboWarp の利用を推奨します。
- `level.dat` にスポーン地点がない場合は、最初のリージョンの中央付近のチャンクから始めます。
- リソースパックのモデル/テクスチャの overlay 範囲、複数パックのスタック、カスタムアイテムモデルは対象外です。

## サンプル

![model showcase](examples/model_showcase.png)

- `examples/synthetic_world.sb3` … テスト用の合成ワールド（丘・池・木・小さな塔）。`examples/synthetic_world.png` は xyo で描画したもの。
- `examples/VanillaCargoSample.sb3` … 手元の VanillaCargoSample の地下貨物室。`examples/VanillaCargoSample.png` は xyo で描画したもの。上の長いコマンドで生成しました。
- `examples/model_showcase.sb3` … モデル機能の展示用合成ワールド。金・草・葉・ガラス・ダイヤのフルキューブと、階段、スラブ、フェンス、壁、トラップドア、ドアを並べています。`examples/model_showcase.png` は xyo で描画したもの。

いずれも既定の 480×360、テクスチャ付きブロックモデルモードです。サンプルの `.sb3` には、変換時に指定した Minecraft クライアント JAR（26.2）由来のモデル/テクスチャが埋め込まれています。再配布・公開する場合は、Minecraft およびリソースパックの利用条件に従ってください。

画像に映っている緑の旗と停止ボタンは xyo プレイヤーの UI で、`.sb3` 自体には含まれません。

## テストと検証

```sh
cd tools/mc2sb3
python3 -m unittest discover -s tests -v
```

- 28 テスト: NBT 読み書き、1.18 の 20 エントリパレットの 64bit またぎ、1.12/1.16/1.18 のブロック一致、greedy meshing、カメラ変換、色、PNG デコード、リソースパックの平均色、ブロック状態プロパティの保持、blockstate の variant/親モデル/テクスチャ変数の解決、フル立方体とスラブの面生成、透明な隣接ブロックの面カリング、Scratch のペン座標補正、テクスチャ付き SB3 の生成、SB3 の構造、合成ワールド 3 形式の変換、既定解像度 480×360 を確認します。
- `tests/test_mc2sb3.py` の `XyoRenderTest` は、`packages/xyo-cpp/build/xyo` があれば実際に `xyo play` をヘッドレス実行してスクリーンショットを撮り、フラット描画の地形色と、テクスチャ付きモードの赤いブロックの色を確認します。xyo が無い環境ではスキップされます。`MC2SB3_XYO_E2E=0` でも無効化できます。
- 参考として、TurboWarp 版 scratch-vm で読み込み・入力・速度を確認するスクリプトもあります。

```sh
node tests/scratch_vm_smoke.cjs examples/synthetic_world.sb3
node tests/scratch_vm_bench.cjs examples/synthetic_world.sb3 2
node tests/scratch_vm_bench.cjs examples/VanillaCargoSample.sb3 2
```

scratch-vm が `refs/scratch-vm` に無い場合は `skipped` と表示して終了します。`SCRATCH_VM_PATH` で場所を指定できます。スモークテストでは、緑の旗のあとに `frame_no` が進むことと、W キーでカメラの z 座標が変わることを確認します。

`scratch_vm_bench.cjs` はレンダラーなしで scratch-vm のスクリプト処理だけを回す参考値です（ペンの実際の描画や SVG/HTML の描画は含みません）。数値は実行環境や負荷で大きく変わるため、手元の環境で確認してください。実機の Scratch/TurboWarp ではさらにペン描画のコストが加わります。

## ファイル構成

```
tools/mc2sb3/
  mc2sb3.py                 コマンドラインの入口
  mc2sb3lib/
    nbt.py                  NBT デコーダ
    anvil.py                .mca / level.dat / チャンクの読み込み（ブロック状態プロパティを保持）
    blocks.py               ブロック名の分類（フラット用 / モデル用）
    assets.py               クライアント JAR・リソースパックの読み込み
    textures.py             PNG → 16×16 テクスチャ、tint/shade 済みマテリアル
    models.py               blockstates / block models / 要素の解決
    model_mesh.py           モデル面のメッシュ化（フル立方体の greedy + 非立方体の個別面）
    legacy_blocks.py        1.12 以前の数値 ID の対応表
    colors.py               近似色、面の陰影、PNG デコーダ、リソースパックの平均色
    mesh.py                 ボクセル配列、フラット用 greedy meshing
    sb3.py                  SB3（プロジェクト JSON）ビルダー
    scratch3d.py            フラット描画の Scratch ビューア生成
    scratch3d_tex.py        テクスチャ付き描画の Scratch ビューア生成
    convert.py              変換パイプラインとカメラ選択
  tests/
    test_mc2sb3.py          単体テスト + 任意の xyo 描画テスト
    world_fixture.py        テスト用の NBT ライターと合成ワールド
    scratch_vm_smoke.cjs    任意の scratch-vm スモークテスト
    scratch_vm_bench.cjs    任意の scratch-vm ベンチマーク
  examples/
```

## メモ

- Scratch のカスタムブロックは `warp="true"`（画面を再描画せずに実行）で生成しています。
- 描画負荷は「面の数」と「画面を覆うピクセル数」の両方、テクスチャモードではさらに「1 画素あたりのテクスチャ参照」に比例します。まず `--radius`、`--scale`、`--tex-size` を調整するのが効果的です。
- 深度は 1/z をバッファに保存し、三角形の内部では画面座標に対して線形補間しています。テクスチャ座標は u/z・v/z を線形補間してから深度で割るので、遠近感のある面でも模様が正しく補間されます。
- 近クリップはビュー空間でポリゴンをクリップしてから三角形に分割します。UV もクリップ点で補間してから投影します。
- テクスチャの解像度は Scratch のリスト容量と速度を優先して 16×16（または 8×8）に正規化しています。高解像度パックの画素をそのまま保持するわけではありません。
- Scratch のペンは、直径がちょうど 1 または 3 のとき座標を +0.5 ずらす Scratch 2 互換の挙動があります。このツールはバッファの画素中心がペン層の画素中心に一致するよう座標を補正しているので、`--scale 1`（480×360）ではテクスチャを 1 画素ずつにじまず描けます。`--scale` を 2 以上にすると 1 バッファ画素を太いペンで描くため、細部は多少ぼやけます。
- ネザー、エンドは `--dimension nether` / `--dimension end` で切り替えられます。新レイアウトでは `dimensions/minecraft/the_nether/region` / `the_end/region` を読みます。
- HUD は別スプライトです。Scratch のエディターで `HUD` スプライトの表示をオフにすると、操作説明を隠して眺められます。
- ブロックモデルの `uvlock` と、`shade_direction_override` は完全には再現していません。向き付きブロックのテクスチャの回転が一部ずれる場合があります。

### English (short)

`mc2sb3` converts a Minecraft Java Edition world (Anvil `.mca`, from 1.12-era numeric IDs through modern paletted and 1.21.9+ layouts) into a self-contained Scratch 3 / TurboWarp `.sb3`. The default internal resolution is 480×360 (`--scale 1`). Without asset files it uses a fast flat-colour greedy-meshed viewer. Supplying `--client-jar <Minecraft client jar>` (or `--models --resource-pack <pack>`) enables real blockstate/model geometry and per-pixel textures: block variants and multipart states, model parent chains, elements, UVs, rotations, tinting, cut-out alpha, greedy merging for full cubes and individual face geometry for stairs, slabs, doors, fences, plants, and other non-cube blocks. A custom-block pen rasterizer clips in view space, interpolates UVs perspective-correctly through a 1/z depth buffer, and paints horizontal spans. Use WASD to move, arrow keys to look, Q/E to move vertically, and Space to sprint. No third-party Python packages are required. The sample SB3 files embed textures from the Minecraft 26.2 client JAR used to generate them.
