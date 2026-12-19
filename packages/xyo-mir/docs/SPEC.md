# xyo-mir v2 仕様書（純粋 Scratch 中間表現・C++20）

`xyo-mir` はランタイム・GC・LLVM に一切依存しない **純粋な Scratch 構造化 SSA 中間表現（IR）ライブラリ & CLI** である。旧 Rust 実装から C++20 へ移植され、パーサー・構造化 IR（高レベル MIR v2 と低レベル Dialect IR）・最適化パス群が `xyo-cpp` から `packages/xyo-mir` スタンドアロンライブラリへ完全に抽出された。外部ランタイム（例: `xyo-cpp`）が `xyo::mir` として依存する側であり、`xyo-mir` がランタイム側へ依存することはない（循環依存なし）。

名前空間は `xyo::mir`（高レベル MIR v2・パーサー・基盤）、`xyo::mir::opt`（最適化パス）、`xyo::mir::analysis`（依存グラフ・フローグラフ）、`xyo::mir::dialect`（低レベル Dialect IR）、`xyo::mir::cast`（Scratch キャスト意味論）、`xyo::mir::val`（NaN-boxed 値ビット）。

---

## ビルド（CMake）

```sh
cmake -S packages/xyo-mir -B packages/xyo-mir/build -G Ninja
cmake --build packages/xyo-mir/build
```

- C++20 必須（`CMAKE_CXX_STANDARD 20`）。
- CMake ターゲット: 静的ライブラリ `xyo_mir`（別名 `xyo::mir`）、CLI 実行ファイル `xyo-mir`（`tools/xyo-mir/main.cpp`）、テスト `xyo-mir-tests`（CTest 名 `xyo-mir-unit`）。
- 既定で `-fno-exceptions -fno-rtti`（オプション `XYO_MIR_NO_EXCEPTIONS=ON`。MSVC では `/EHs-c- /GR-`）。エラーは例外でなく `std::optional` と `std::string* err` 出力パラメータで返す。
- 必須の外部依存は zlib のみ（`find_package(ZLIB REQUIRED)`、`ZLIB::ZLIB`。Emscripten では `-sUSE_ZLIB=1`）。
- オプション: `XYO_MIR_BUILD_CLI`（既定 ON）、`XYO_MIR_BUILD_TESTS`（既定 ON）、`XYO_MIR_JSON_YYJSON`（既定 OFF。ON でシステム yyjson 利用）。

他プロジェクトからの利用:

```cmake
add_subdirectory(path/to/packages/xyo-mir)
target_link_libraries(my_app PRIVATE xyo::mir)
```

---

## レイヤー構成

```text
.sb3 / .sb2 / project.json
   │
   ▼  [基盤]    src/json.cpp / src/zip.cpp / src/cast.cpp / value_bits.hpp
   │            JSON DOM（JsonValue）・ZIP リーダ/ライタ・Scratch キャスト意味論
   │            （xyo::mir::cast）・NaN-boxed 値ビット定義（xyo::mir::val）
   │
   ▼  [パーサー] src/sb3_parser.cpp / src/sb2_parser.cpp
   │            SB3: .sb3 zip / project.json → 型付き Sb3Project AST（IR 非依存）
   │            SB2: Scratch 2.0 project.json → 標準化 Sb3Project
   │                 （sb2_specmap.hpp の opcode 変換表、isSb2Json 検出で SB3 入口から委譲）
   │
   ▼  [Lowering] src/lower_sb3.cpp
   │            Sb3Project → mir::Module（lowerProject / lowerProjectWithExtensions）
   │
   ▼  [高レベル MIR v2] src/mir.cpp / src/host_ops.cpp
   │            構造化 SSA IR（Module schemaVersion=2）。OpKind 89 種、
   │            HostOp カタログ 90 種（kHostOpCount=90）、拡張ブロック仕様（ext.hpp）
   │       ▲
   │       │  IR → IR（同一スキーマ上の多段最適化）
   ▼  [最適化]  src/opt/（11 パスモジュール + 統括 opt.cpp）
   │            optimizeModule が順に実行し OptStats を返す
   │
   ▼  [検証・出力・解析]
   │            src/verifier.cpp   検証（verifyModule）
   │            src/printer.cpp    人間可読テキスト出力（片方向、パーサーなし）
   │            src/deps.cpp       スクリプト依存グラフ（xyo::mir::analysis）
   │            src/flow_graph.cpp フローグラフ、cfg_type_hint.hpp 型ヒント
   │            + JSON シリアライズ（正本、各バックエンドへ受け渡し）
   │
   ▼  [低レベル Dialect IR] src/dialect/（xyo::mir::dialect）
                MLIR 風 SSA（Module/Block/Region/Op/Value、!xyo.value 等の型）
                + EvalHooks（脱結合された評価フック）+ 標準最適化パイプライン
                LLVM/GC/ランタイム非依存（!xyo.ctx の lowering はホスト側の責務）
```

---

## 設計原則

1. **正本は構造化データ（JSON）、テキストは片方向 Printer のみ**
   - 文字列 IR パーサーは持たない。
   - `printModule`（`xyo_mir/printer.hpp`）が変数名・リスト名・文字列定数を解決した人間可読テキストを出力する。
2. **High IR と Optimized IR は同一スキーマ**
   - すべての最適化パスが `Module -> Module` として反復・合成できる（`xyo::mir::opt`）。
3. **ランタイム非依存・バックエンド非依存**
   - Value ABI（NaN-boxing / ホストハンドル）、中断実装（状態機械 / ファイバ）、GPU/CPU 実行手段はすべて外部バックエンドの責務とする。
   - 定数畳み込みに必要なランタイム評価は `dialect::EvalHooks` 関数ポインタ表へ切り離し、ホストが `setEvalHooks` で登録する。未登録時は数値・真偽値・空文字列のみを正確に扱う純粋な既定実装が使われる。
4. **意味的リスト演算（`ListZip` / `ListMapScalar`）**
   - `runListVec` が反復間独立・非中断・リスト長不変な `CtrlForEach` ループを検出し、高レベルなリスト演算 Op へ昇格する。

---

## 高レベル MIR v2

- `xyo::mir::Module`（`schemaVersion = 2`）が `Target`（stage/sprite）を持ち、各ターゲットが変数（`VarDecl`）・リスト（`ListDecl`）・手続き（`Procedure`）・スクリプト（`Script`）を持つ。スクリプト本体は `Region`（`BlockParam` 列 + `OpNode` 列）で、`CtrlIf` / `CtrlRepeat` / `CtrlForEach` / `CtrlWhile` / `CtrlForever` などが region を入れ子にする（ブロック木と同型の構造化 SSA）。
- `OpKind` は 89 種（`kOpKindCount = 89`）。`Op` はタグ付き平坦構造体で、工場関数（`Op::constF64`、`Op::scAdd`、`Op::varGet`、`Op::ctrlRepeat`、`Op::hostCall` など）から構築する。
- 型情報は `ValType`（any/f64/i64/bool/str/color）、14 ビット `TypeMask` ラティス、`EffectMask` 副作用分類、`IntRange`、`VarFacts` / `ListFacts`（`xyo_mir/types.hpp`）。
- ホスト操作カタログ `HostOp`（`xyo_mir/host_ops.hpp`）は標準ブロック + Pen 拡張の 90 種（`kHostOpCount = 90`）。実行はせず、結果型・yield 可能性・副作用のみを分類する（`hostOpResultType` / `hostOpMayYield` / `hostOpEffects`）。
- 拡張ブロックは `ExtBlockSpec` / `ExtensionRegistry`（`xyo_mir/ext.hpp`）で記述し、`lowerProjectWithExtensions` が `ExtCall` op へ落とす。
- JSON ラウンドトリップ: `moduleToJson` / `moduleFromJson`（`mir.hpp`）。
- 検証: `verifyModule`（`verifier.hpp`）。スキーマ版・値の重複/未定義・型・変数/リスト/文字列の妥当性・引数数・予期せぬ yield を検査し、`VerifyError` を順序どおり蓄積する。

### 最適化パス（11 モジュール / 12 入口）

`xyo::mir::opt::optimizeModule(Module&)` が以下のパスを順に実行し、`OptStats` を返す。各パスは `size_t`（書き換え数）を返す個別入口 `run*` でも呼べる（list_vec モジュールが `runFuseListNumeric` と `runListVec` の2入口を持つ）。

| # | ソース | 入口 | 内容 |
| --- | --- | --- | --- |
| 1 | `src/opt/proc_summary.cpp` | `runProcSummary` | 手続き間の効果・yield サマリ |
| 2 | `src/opt/type_flow.cpp` | `runTypeFlow` | 14-bit TypeMask 伝播・変数型推論 |
| 3 | `src/opt/int_range.cpp` | `runIntRange` | 整数区間解析 |
| 4 | `src/opt/specialize.cpp` | `runSpecialize` | 型事実による数値特殊化 |
| 5 | `src/opt/list_vec.cpp` | `runFuseListNumeric` | 数値リスト読みの融合 |
| 6 | `src/opt/const_fold.cpp` | `runConstFold` | 演算事前計算（定数畳み込み） |
| 7 | `src/opt/cse.cpp` | `runCse` | 共通部分式除去 |
| 8 | `src/opt/dce.cpp` | `runDce` | デッドコード・到達不能 Op 削除 |
| 9 | `src/opt/loop_promote.cpp` | `runLoopPromote` | ループ変数の SSA iter_args 昇格 |
| 10 | `src/opt/const_loop.cpp` | `runConstLoopFold` | 定数 warp ループの閉形式畳み込み |
| 11 | `src/opt/if_hoist.cpp` / `list_vec.cpp` | `runIfHoist` / `runListVec` | if 重複純粋式の巻き上げ / リスト演算化（`ListZip` / `ListMapScalar`） |

パス 6–8 は固定点まで繰り返し、最後に後処理として再度実行する。統計は `formatOptStats` で `opt stats: ...` 診断行として出力される。

### 依存グラフ解析（`xyo::mir::analysis`）

- `analyzeDependencies(Module)` → `DependencyGraph`：スクリプトごとのメモリ読み書き要約（`ScriptSummary`、手続き呼び出しも推移的に含む）、Bernstein 競合辺（`conflicts`）、並列実行グループ（`parallel_groups`、連結成分）、spawn 辺（`spawn_edges`、broadcast / backdrop switch / clone）。
- 出力: JSON（`dependencyGraphToJson`）または Graphviz DOT（`DependencyGraph::toDot()`）。
- 補助: `MemKey`（var/list/field/global）、`AccessNote`（worker 化できない理由の診断）、`UnionFind`、`ConflictGraph`、`buildConflictGraph` / `conflictGraphToDot`。
- フローグラフ（`flow_graph.hpp`：`buildFlowGraphFromLookup`、`FlowGraph::dominates`）と CFG 型ヒント（`cfg_type_hint.hpp`：`cfgNumericShadowWorthAnalyzing`、`CfgTypeHintTelemetry`）も同名前空間に置く。

---

## 低レベル Dialect IR（`xyo::mir::dialect`）

MLIR の設計（dialect/op/region/block-argument による SSA・verifier・pass pipeline）を最小限自前実装した IR。`print()` の出力は MLIR generic syntax として読める。

- 型: `!xyo.value`（NaN-boxed 値ビット列）、`!xyo.f64`、`!xyo.bool`、`!xyo.i64`、`!xyo.i32`、`!xyo.ptr`、`!xyo.ctx`（関数引数のみ）。属性は `Attr` / `AttrMap`。
- 構造: `Module`（arena 確保 `alloc`/`create`、`createFunction`、`functions()`、`forEachOp`、`opCount()`、`print()`）、内部型 `Module::Function`、`Block`、`Region`、`Op`、SSA 値 `Value`。`Builder` が `xyo.add` 等の op 生成ヘルパを提供する。
- 構造化制御フロー: `xyo.if` / `xyo.while` / `xyo.repeat` / `xyo.forever` の region と block argument。
- op 性質述語: `isPure` / `isReadOnly` / `isRegionOp` / `isTerminator` / `regionCount`（名前引き。`dialect::opinfo` 名前空間でも引ける）。未知 op は保守的に副作用ありとみなす。
- 検証: `dialect::verify`（SSA 定義順・region の入れ子・終端命令・型整合）。
- パス: `canonicalize`（定数畳み込み・自明な簡約）、`cse`（block 内 CSE）、`hoistIfDuplicates`（if 領域またぎ CSE）、`dce`（未使用 pure op 除去）、`promoteNumericLoopVars`（数値変数の f64 loop-carried SSA 昇格）、`inlineSmallProcedures`（小さい純粋手続きのインライン化）。標準形は `runStandardPipeline`（canonicalize → cse → dce → 数値昇格 → canonicalize を核に、定数ループ畳み込み・融合・巻き上げ・後段 CSE を含む）。
- 評価フック: `EvalHooks`（`add`/`sub`/`mul`/`div`/`mod`/`lt`/`gt`/`eq`/`truthy`/`to_num`/`int_exact_ok`/`num`/`round`/`join`/`int_literal_bits` の関数ポインタ表）。`setEvalHooks` / `getEvalHooks`。ホスト（`xyo-cpp` 等）が実ランタイム評価器を登録することでヒープ文字列を含む値も正確に畳み込める。未登録時は純粋な既定実装（数値・真偽値・空文字列のみ正確、ヒープ文字列タグは保守的）。

---

## パーサー

- SB3（`sb3_parser.hpp`）: `parseSb3File` / `parseSb3Bytes` / `parseSb3Json` / `parseSb3JsonText` が zip コンテナと生 JSON の両対応で `Sb3Project` AST を作る。`extractProjectJsonFromBytes` で `project.json` を取り出す。TurboWarp `_twconfig_` オプションは `Sb3TwOptions` に入る。
- SB2（`sb2_parser.hpp` / `sb2_specmap.hpp`）: `isSb2Json` で判定し、`parseSb2Json` / `parseSb2Project` が標準化 `Sb3Project` へ変換する（ステージ先頭、決定論的な block id）。opcode 変換表は `sb2SpecMap()`。
- 基盤: JSON（`json.hpp` の `JsonValue` / `jsonParse` / `jsonStringify` / `jsonStringifyPretty`）、ZIP（`zip.hpp` の `ZipReader` / `ZipWriter`、stored/deflate）、Scratch キャスト意味論（`cast.hpp`、名前空間 `xyo::mir::cast`）、NaN-boxed 値ビット（`value_bits.hpp`、名前空間 `xyo::mir::val`）。

---

## CLI

```text
xyo-mir lower <INPUT> [-o|--output <PATH>] [--format json|text] [--opt]
xyo-mir opt   <INPUT> [-o|--output <PATH>] [--format json|text]
xyo-mir print <INPUT> [--opt]
xyo-mir verify <INPUT>
xyo-mir deps  <INPUT> [--dot]
```

- `lower`: `.sb3` / `project.json` をパースして IR へ落とす。既定 `--format text`。`--opt` で最適化してから出力（検証込み）。
- `opt`: MIR JSON（または `.sb3` / `project.json`）に最適化レイヤーを実行する。既定 `--format json`。統計は stderr へ `opt stats: ...` と出す。
- `print`: 人間可読テキストで出力する（`--opt` 可）。
- `verify`: 検証し、成功時に `ok: <name> (<n> targets)` を出す。
- `deps`: 最適化後にスクリプト依存を解析する。既定は JSON、`--dot` で Graphviz DOT。
- `.sb3` 以外の入力は MIR JSON として試行し、失敗時は project としてパース＋lower する。
- 終了コード: `0` 成功（`--help` 含む）、`1` 実行時エラー、`2` 使用法エラー。
