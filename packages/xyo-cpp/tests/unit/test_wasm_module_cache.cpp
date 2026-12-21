// xyo-cpp: WASM インクリメンタルコンパイルのモジュールキャッシュ検証。
//
// ネイティブでは実ブリッジは常に失敗するため、偽の instantiate/release
// アロケータを登録してキャッシュの論理（ヒット・参照カウント・退去・
// ハンドル再利用安全性）を検証する。
#include "../../src/wasm/module_cache.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using xyo::wasm::ModuleCacheStats;

struct FakeAllocator {
    int nextHandle = 0;
    int instantiateCalls = 0;
    int releaseCalls = 0;
    bool failNext = false;
    std::vector<bool> live;  // handle -> live フラグ

    int instantiate(const void*, int, bool, int) {
        ++instantiateCalls;
        if (failNext) {
            failNext = false;
            return -1;
        }
        // 解放済みスロットを再利用する（JS 側の xyoFreeModules と同じ）。
        for (size_t i = 0; i < live.size(); ++i) {
            if (!live[i]) {
                live[i] = true;
                return int(i);
            }
        }
        live.push_back(true);
        return int(live.size()) - 1;
    }
    void release(int handle) {
        ++releaseCalls;
        if (handle >= 0 && size_t(handle) < live.size())
            live[size_t(handle)] = false;
    }
};

FakeAllocator alloc;

int fakeInstantiate(const void* bytes, int len, bool optimize, int kind) {
    return alloc.instantiate(bytes, len, optimize, kind);
}
void fakeRelease(int handle) { alloc.release(handle); }

int g_fail = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        ++g_fail;
        std::fprintf(stderr, "module_cache FAIL: %s\n", what);
    }
}

} // namespace

int test_wasm_module_cache_main() {
    using namespace xyo::wasm;
    resetModuleCacheForTest();
    configureModuleCache(fakeInstantiate, fakeRelease);

    const uint8_t moduleA[16] = {0, 97, 115, 109, 1, 2, 3, 4,
                                 5, 6, 7, 8, 9, 10, 11, 12};
    const uint8_t moduleB[16] = {0, 97, 115, 109, 1, 2, 3, 4,
                                 5, 6, 7, 8, 9, 10, 11, 13};  // 末尾だけ違う

    // 1. 初回はミスで新規ハンドル
    const int h1 = instantiateModuleCached(moduleA, sizeof(moduleA), false, 1);
    check(h1 >= 0, "first instantiate returns a handle");
    check(alloc.instantiateCalls == 1, "first instantiate hits host once");

    // 2. 同一内容はヒットして同じハンドル、host への再 instantiate 無し
    const int h2 = instantiateModuleCached(moduleA, sizeof(moduleA), false, 1);
    check(h2 == h1, "same bytes reuse the same handle");
    check(alloc.instantiateCalls == 1, "hit skips host instantiate");

    // 3. 違う内容は別モジュール
    const int h3 = instantiateModuleCached(moduleB, sizeof(moduleB), false, 1);
    check(h3 != h1, "different bytes produce a different handle");
    check(alloc.instantiateCalls == 2, "distinct bytes instantiate again");

    // 4. entryKind が違えば同じ bytes でも別扱い（テーブル登録が違う）
    const int h4 = instantiateModuleCached(moduleA, sizeof(moduleA), false, 2);
    check(h4 != h1, "entryKind is part of the cache key");
    check(alloc.instantiateCalls == 3, "kind mismatch instantiates again");

    // 5. 共有参照の片方を release しても実 release は起きない
    check(releaseModuleCached(h1), "release of shared handle is managed");
    check(alloc.releaseCalls == 0, "shared release does not hit host yet");
    check(alloc.live[size_t(h1)], "shared handle stays live");

    // 6. 残りの参照を全て release すると実 release が 1 回だけ起きる
    check(releaseModuleCached(h2), "second release is managed");
    check(alloc.releaseCalls == 1, "final release hits host exactly once");
    check(!alloc.live[size_t(h1)], "handle is freed at refcount zero");

    // 7. 退去後は再 instantiate される（JS のハンドル再利用を真似る）
    const int h5 = instantiateModuleCached(moduleA, sizeof(moduleA), false, 1);
    check(alloc.instantiateCalls == 4, "evicted content re-instantiates");
    check(alloc.live[size_t(h5)], "re-instantiated handle is live");

    // 8. 統計の整合
    ModuleCacheStats stats = moduleCacheStats();
    check(stats.misses == 4, "stats misses match host instantiations");
    check(stats.hits == 1, "stats hits count reuse");
    check(stats.evictions == 1, "stats evictions count real releases");

    // 9. instantiate 失敗はキャッシュに残さない
    alloc.failNext = true;
    const int bad = instantiateModuleCached(moduleB, sizeof(moduleB), false, 7);
    check(bad == -1, "host failure propagates as -1");
    stats = moduleCacheStats();
    check(stats.failures == 1, "stats count instantiate failures");
    // 失敗後の再試行は（別 kind なら）ちゃんと instantiate される
    const int retry = instantiateModuleCached(moduleB, sizeof(moduleB), false, 7);
    check(retry >= 0, "failed content can be retried");

    // 10. 管理外ハンドルは releaseModuleCached が false を返す
    check(!releaseModuleCached(-1), "negative handle is not managed");
    check(!releaseModuleCached(9999), "foreign handle is not managed");

    // 11. 同内容の 2 番目の参照は共有し、片方の release では退去しない
    const int h6 = instantiateModuleCached(moduleB, sizeof(moduleB), false, 1);
    // h6 は h3 と同内容。h3 はまだ生きているのでヒットする。
    check(h6 == h3, "still-live content dedups");
    check(alloc.instantiateCalls == 6, "dedup skips host instantiate again");
    const int releasesBefore = alloc.releaseCalls;
    releaseModuleCached(h6);
    check(alloc.releaseCalls == releasesBefore,
          "partial release does not evict shared module");
    check(alloc.live[size_t(h3)], "shared module stays live after one release");

    // 12. 全ハンドルを正しく後始末（参照カウントの総数と一致させる）
    releaseModuleCached(h5);
    releaseModuleCached(h4);
    releaseModuleCached(retry);
    // h3/h6 は refs=2 から h6 分を 11 で release 済み。ここの h3 で 0 になり
    // 実 release される。
    const int releasesBeforeFinal = alloc.releaseCalls;
    releaseModuleCached(h3);
    check(alloc.releaseCalls == releasesBeforeFinal + 1,
          "last reference performs the real release");

    resetModuleCacheForTest();
    std::printf("wasm_module_cache: %s\n", g_fail ? "FAILURES" : "PASS");
    return g_fail;
}
