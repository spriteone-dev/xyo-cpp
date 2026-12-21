// xyo-cpp: WASM インクリメンタルコンパイルのモジュールキャッシュ実装。
//
// 設計は module_cache.hpp を参照。例外を使わず、失敗は -1/false で返す。
// スケジューラのワーカスレッドからも呼ばれ得るため、すべて mutex で守る。
// JS 側の instantiate/release はブリッジ内で完了まで同期なので、ロック中
// に呼んでもデッドロックしない（再入は発生しない）。
#include "module_cache.hpp"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace xyo::wasm {
namespace {

struct CacheKey {
    uint64_t hash = 0;
    size_t len = 0;
    int entryKind = 0;
    bool operator==(const CacheKey& other) const {
        return hash == other.hash && len == other.len &&
               entryKind == other.entryKind;
    }
};

struct CacheKeyHash {
    size_t operator()(const CacheKey& key) const {
        return size_t(key.hash) ^ (size_t(key.len) << 1) ^
               (size_t(key.entryKind) << 32);
    }
};

struct CacheEntry {
    // 完全一致検証用にバイト列を保持する。AOT capture のフォールバック
    // としても使える（cacheBytes）。
    std::vector<uint8_t> bytes;
    int handle = -1;
    int entryKind = 0;
    uint32_t refs = 0;
};

struct CacheState {
    std::mutex mutex;
    RawInstantiateFn instantiate = nullptr;
    RawReleaseFn release = nullptr;
    // 内容キー → エントリ。キーのハッシュは FNV-1a で、衝突は bytes の
    // 完全一致検査で排除する。
    std::unordered_multimap<CacheKey, size_t, CacheKeyHash> byKey;
    // entries[handle] = byKey 側の実体インデックスではなく、entry そのもの
    // へのポインタを保つため deque 相当に id ベースで管理する。
    std::vector<CacheEntry> entries;
    std::unordered_map<int, size_t> byHandle;  // handle → entries index
    ModuleCacheStats stats;
};

CacheState& state() {
    static CacheState* s = new CacheState();
    return *s;
}

bool incrementalEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("XYO_WASM_INCREMENTAL");
        return !(env && env[0] == '0' && env[1] == '\0');
    }();
    return enabled;
}

uint64_t hashBytes(const uint8_t* data, size_t len) {
    // FNV-1a 64bit。ハッシュは高速経路で、正しさは完全一致検査が担う。
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < len; ++i) {
        hash ^= data[i];
        hash *= 1099511628211ull;
    }
    // len も混ぜておくと prefix 衝突に強い。
    hash ^= len;
    hash *= 1099511628211ull;
    return hash;
}

} // namespace

void configureModuleCache(RawInstantiateFn instantiateFn,
                          RawReleaseFn releaseFn) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    s.instantiate = instantiateFn;
    s.release = releaseFn;
}

void resetModuleCacheForTest() {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    s.byKey.clear();
    s.entries.clear();
    s.byHandle.clear();
    s.stats = ModuleCacheStats{};
    s.instantiate = nullptr;
    s.release = nullptr;
}

int instantiateModuleCached(const void* bytes, size_t len,
                            bool optimizeWithHost, int entryKind) {
    auto& s = state();
    if (!bytes || !len || !s.instantiate) return -1;
    if (!incrementalEnabled())
        return s.instantiate(bytes, int(len), optimizeWithHost, entryKind);

    const auto* data = static_cast<const uint8_t*>(bytes);
    CacheKey key{hashBytes(data, len), len, entryKind};

    std::lock_guard lock(s.mutex);

    // 完全一致するエントリを探す（ハッシュ衝突は bytes で弾く）。
    // Emscripten -O2 では unordered_multimap::equal_range が既知キーに
    // 空を返す誤コード生成が観測されたため、バケット走査で調べる。
    const size_t bucket = s.byKey.bucket(key);
    for (auto it = s.byKey.begin(bucket); it != s.byKey.end(bucket); ++it) {
        if (!(it->first == key)) continue;
        CacheEntry& entry = s.entries[it->second];
        if (entry.refs > 0 && entry.bytes.size() == len &&
            std::memcmp(entry.bytes.data(), data, len) == 0) {
            ++entry.refs;
            ++s.stats.hits;
            return entry.handle;
        }
    }

    // ミス: 生 instantiate（ロック内だがブリッジは同期完結）。
    const int handle =
        s.instantiate(bytes, int(len), optimizeWithHost, entryKind);
    if (handle < 0) {
        ++s.stats.failures;
        return -1;
    }

    CacheEntry entry;
    entry.bytes.assign(data, data + len);
    entry.handle = handle;
    entry.entryKind = entryKind;
    entry.refs = 1;
    const size_t index = s.entries.size();
    s.entries.push_back(std::move(entry));
    s.byKey.emplace(key, index);
    s.byHandle[handle] = index;
    ++s.stats.misses;
    return handle;
}

bool releaseModuleCached(int handle) {
    if (handle < 0) return false;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    auto hit = s.byHandle.find(handle);
    if (hit == s.byHandle.end()) return false;
    CacheEntry& entry = s.entries[hit->second];
    if (entry.refs == 0) return true;  // 二重 release は黙って吸収
    if (--entry.refs > 0) return true;

    // 参照が尽きたので実際に解放し、索引から外す。
    // entries ベクトルは縮めず「墓標」にする（byKey/byHandle からは消える）。
    if (s.release) s.release(handle);
    ++s.stats.evictions;
    s.byHandle.erase(hit);
    // byKey 側からも除去する（内容検査が refs>0 を要求するので残っていても
    // 再利用はされないが、テーブルを小さく保つ）。
    if (!entry.bytes.empty()) {
        CacheKey key{hashBytes(entry.bytes.data(), entry.bytes.size()),
                     entry.bytes.size(), entry.entryKind};
        // バケットローカルイテレータは erase に直接渡せないため、
        // グローバル走査で同じ要素を探す（エントリ数は小さい）。
        for (auto it = s.byKey.begin(); it != s.byKey.end(); ++it) {
            if (it->second == hit->second && it->first == key) {
                s.byKey.erase(it);
                break;
            }
        }
    }
    entry.bytes.clear();
    entry.bytes.shrink_to_fit();
    entry.handle = -1;
    return true;
}

ModuleCacheStats moduleCacheStats() {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.stats;
}

} // namespace xyo::wasm
