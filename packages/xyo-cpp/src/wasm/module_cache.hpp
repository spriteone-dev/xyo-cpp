// xyo-cpp: WASM インクリメンタルコンパイルのモジュールキャッシュ。
//
// 生成 wasm モジュールは mutable global を持たず、状態はすべて共有線形
// メモリのスロット経由なので、**同一バイト列のインスタンスは共有して
// 安全**。そこで instantiate を内容アドレス化し、同じ内容のモジュール
// （スクリプトの clone、編集で変わっていないリージョン/ループ、差し替え
// 後に元へ戻した場合など）はコンパイル・JS 側 instantiate・Binaryen
// 最適化を再実行せず既存ハンドルを再利用する。これが WASM バックエンドの
// インクリメンタルビルドの中核。
//
// 所有権: キャッシュヒット毎に参照カウントを増やし、release で減らす。
// 参照が 0 になった時点で初めて JS 側へ実際の release を送る（異なる
// HotCode 同士が同一ハンドルを保持していても、片方の破棄で他方が
// 壊れない）。ヒットごとの acquire/release は必ず対になる必要がある。
// メモリは個別内容の数に比例するだけで、再コンパイル回数には比例しない。
#pragma once

#include <cstddef>
#include <cstdint>

namespace xyo::wasm {

struct ModuleCacheStats {
    uint64_t hits = 0;       // 既存ハンドルを再利用した回数
    uint64_t misses = 0;     // 新規に instantiate した回数
    uint64_t evictions = 0;  // 参照 0 で実際に release した回数
    uint64_t failures = 0;   // instantiate が失敗した回数
};

/// キャッシュが利用する生 instantiate/release フック。
/// host_bridge.cpp が EM_JS ブリッジを登録する。テストでは偽の
/// アロケータを登録してネイティブでもキャッシュの論理を検証する。
using RawInstantiateFn = int (*)(const void* bytes, int len,
                                 bool optimizeWithHost, int entryKind);
using RawReleaseFn = void (*)(int handle);

void configureModuleCache(RawInstantiateFn instantiate, RawReleaseFn release);

/// テスト用: キャッシュ内容とフックをすべて初期状態へ戻す。
/// 登録済みハンドルの release は呼ばない（偽アロケータのテスト専用）。
void resetModuleCacheForTest();

/// キャッシュ経由の instantiate。bytes の内容が過去のモジュールと一致
/// すれば既存ハンドルを参照カウント +1 で返し、JS 側 instantiate と
/// （最適化フラグ付きの）Binaryen 最適化をスキップする。失敗時は -1
/// （エントリは作らない）。entryKind は登録されるテーブルを決めるので
/// キーの一部。
/// XYO_WASM_INCREMENTAL=0 で無効化（生 instantiate に直通）。
int instantiateModuleCached(const void* bytes, size_t len,
                            bool optimizeWithHost, int entryKind);

/// キャッシュ管理ハンドルなら参照カウントを減らし、0 で実 release して
/// true を返す。管理外（-1 や生 instantiate 由来）なら false。
bool releaseModuleCached(int handle);

ModuleCacheStats moduleCacheStats();

} // namespace xyo::wasm
