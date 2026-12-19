# xyo-fmt (`packages/formatter`)

TurboWarp の「きれいにする+」(Clean up Blocks +) と互換性のある、C++20 製・超高速 Scratch `.sb3` / `project.json` フォーマッタです。

- **ランタイム・LLVM 非依存**: `xyo::mir` の JSON/ZIP ユーティリティのみに依存し、`-fno-exceptions -fno-rtti` で軽量・高速に動作します。
- **TurboWarp「きれいにする+」互換 (`--mode columns`)**: 元の X 座標とブロック幅の推定から列を自動グルーピングし、各列内で Y 順に整列・グリッドスナップします。
- **紐づけコメント追従**: 移動したスクリプトに紐づくコメント（`blockId != null`）を移動量 `(dx, dy)` に合わせて自動追従させます。
- **孤立ブロック・未使用カスタムブロック除去（オプション）**: `--delete-orphans` / `--delete-unused-procs` で不要なブロックを安全に削除できます（既定では可逆・無削除）。
- **CI 向けチェックモード**: `--check` で整形済みかどうかを終了コード（0: 整形済み / 1: 差分あり）で判定できます。

## ビルド

```bash
cmake -S packages/formatter -B packages/formatter/build -DCMAKE_BUILD_TYPE=Release
cmake --build packages/formatter/build -j
ctest --test-dir packages/formatter/build --output-on-failure
```

## 使い方

```bash
# TurboWarp きれいにする+ 互換で整形（既定: <input>.fmt.sb3 へ出力）
./packages/formatter/build/xyo-fmt project.sb3

# 上書き整形
./packages/formatter/build/xyo-fmt project.sb3 -i

# CI 向けチェック（変更があれば exit 1）
./packages/formatter/build/xyo-fmt project.sb3 --check

# ハット種別ごとに列を整理 + 孤立ブロック削除
./packages/formatter/build/xyo-fmt project.sb3 -o clean.sb3 --mode category --delete-orphans

# 生の project.json を直接整形
./packages/formatter/build/xyo-fmt project.json -o formatted.json
```

## C++ API

`#include "xyo_fmt/sb3_format.hpp"` から以下を利用できます:

- `xyo::fmt::formatProjectJson(std::string_view jsonText, const FormatOptions&)`
- `xyo::fmt::formatSb3(const uint8_t* data, size_t size, const FormatOptions&)`
- `xyo::fmt::formatSb3File(const char* inPath, const char* outPath, const FormatOptions&)`
- `xyo::fmt::formatProjectJsonFile(const char* inPath, const char* outPath, const FormatOptions&)`
