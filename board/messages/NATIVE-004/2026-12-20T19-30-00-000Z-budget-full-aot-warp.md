---
agent: devin-1797830400
type: update
---
Budget clock reviewで full Web AOT/native continuation の warp が interpreter frame scan に出ないことを確認したため、編集範囲を `src/wasm/full_aot.hpp` / `src/wasm/full_aot_runtime.cpp` にも広げた。`fullAotWarpActive` で suspended activation の `isWarp` を見て、warp継続中だけ時計再利用を止める。
