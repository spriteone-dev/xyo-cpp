# GitHub Actions を使った macOS 実行性能最適化（2026-12-20）

固定 baseline `8a98142405f1855490962af30945576519bbf205` と候補を、
GitHub Actions `macos-15`（Apple M1, arm64）上で比較した。scratch-bench は
`4099437b264c56844ded45c612202815ea025a16` に固定し、release と同じ static LLVM
リンクの headless ビルドを使った。測定は 1 process につき performance suite 1 回、
複数 round を configuration 間で交互実行し、scheduler 以外の checksum が一致する
ことを確認した。

## 採用した変更

### 10 進文字列 parser: fast_float（macOS のみ）

Apple libc++ には浮動小数点 `std::from_chars` がなく、macOS は locale 依存のない
`strtod_l(C locale)` 経路に落ちていた。macOS だけ fast_float v8.3.3 を使い、
それ以外の環境では従来どおり標準ライブラリの浮動小数点 `std::from_chars` を使う。

`tools/bench_number_parse.cpp` を macOS runner 上で base/head 交互 8 round 測定した
結果:

| binary | median ns/call |
| --- | ---: |
| base | 32.270 |
| head | 20.889 |

paired median **1.519×**（min 1.277×、max 1.585×）。出力 checksum は一致した。
Node.js `Number()` との 20,047 case fuzz 比較でも mismatch は 0。

### LLVM machine codegen tier: macOS では aggressive

macOS ビルドでは LLVM ORC JIT の machine-code lowering を
`CodeGenOptLevel::Aggressive` にする。IR optimization pipeline は変えない。
`XYO_JIT_CODEGEN_OPT=default` で従来 tier に戻せる。

static LLVM 3 round の探索測定では、同じ tuned binary に対する aggressive/default
比較で、ホットな浮動小数点ループが全 round で大きく改善した:

| workload | round 1 | round 2 | round 3 |
| --- | ---: | ---: | ---: |
| `math_nbody` | 1.469× | 1.403× | 1.511× |
| `math_mandel` | 1.460× | 1.418× | 1.488× |

scheduler workload は runner 上で分散が大きく、総合スコアだけでは効果を過大/過小に
見積もりやすい。比較スクリプトは official score に加え、scheduler を除いた
compute score も出力する。

## 不採用: LTO + `-mcpu=apple-m1`

`XYO_ENABLE_LTO=ON` と `-mcpu=apple-m1` の組み合わせも static LLVM 3 round で測ったが、
scheduler を除く compute total は median 0.969×、round range 0.938×..1.063× だった。
効果を確認できなかったため release / CMake の既定には採用しない。

## 再現用 workflow

- `macOS Performance Lab`（`.github/workflows/macos-perf.yml`）:
  baseline / fast_float のみ / fast_float+aggressive を回転順で交互計測する。
- `macOS Number Parse Lab`（`.github/workflows/macos-number-parse.yml`）:
  `jsnum::toNumber` の source-level microbenchmark を base/head 交互計測する。

どちらも手動実行で、結果 JSON/Markdown を artifact に保存する。
