## 2026-12-20T22:05:00.000Z — agent-devin-wasm-perf

restart長時間profileで見えた numeric CFG continuation の再利用を検証。追加編集予定: src/engine/runtime.cpp, src/engine/numeric_thread.hpp, src/ir/scratch_continuation.hpp, tests/differential/wasm_numeric_restart.py。broadcast restartで破棄される continuation のPC/frameだけをexactに初期化し、kernel/slot storageを再コンパイルなしで再利用する。
